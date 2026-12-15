// SPDX-License-Identifier: GPL-3.0-or-later

mod cover_cache;
mod file_tags;

pub(crate) use file_tags::FileTags;

use crate::path_key::path_key;
use std::path::{Path, PathBuf};
use std::{fs::File, io::ErrorKind};

use crossbeam_channel::{unbounded, Receiver, Sender};
use lofty::file::FileType;
use lofty::prelude::{Accessor, ItemKey};
use symphonia::core::codecs::{
    CodecType, CODEC_TYPE_AAC, CODEC_TYPE_ALAC, CODEC_TYPE_FLAC, CODEC_TYPE_MP1, CODEC_TYPE_MP2,
    CODEC_TYPE_MP3, CODEC_TYPE_OPUS, CODEC_TYPE_PCM_ALAW, CODEC_TYPE_PCM_F32BE,
    CODEC_TYPE_PCM_F32LE, CODEC_TYPE_PCM_F64BE, CODEC_TYPE_PCM_F64LE, CODEC_TYPE_PCM_MULAW,
    CODEC_TYPE_PCM_S16BE, CODEC_TYPE_PCM_S16BE_PLANAR, CODEC_TYPE_PCM_S16LE,
    CODEC_TYPE_PCM_S16LE_PLANAR, CODEC_TYPE_PCM_S24BE, CODEC_TYPE_PCM_S24BE_PLANAR,
    CODEC_TYPE_PCM_S24LE, CODEC_TYPE_PCM_S24LE_PLANAR, CODEC_TYPE_PCM_S32BE,
    CODEC_TYPE_PCM_S32BE_PLANAR, CODEC_TYPE_PCM_S32LE, CODEC_TYPE_PCM_S32LE_PLANAR,
    CODEC_TYPE_PCM_S8, CODEC_TYPE_PCM_S8_PLANAR, CODEC_TYPE_PCM_U16BE, CODEC_TYPE_PCM_U16BE_PLANAR,
    CODEC_TYPE_PCM_U16LE, CODEC_TYPE_PCM_U16LE_PLANAR, CODEC_TYPE_PCM_U24BE,
    CODEC_TYPE_PCM_U24BE_PLANAR, CODEC_TYPE_PCM_U24LE, CODEC_TYPE_PCM_U24LE_PLANAR,
    CODEC_TYPE_PCM_U32BE, CODEC_TYPE_PCM_U32BE_PLANAR, CODEC_TYPE_PCM_U32LE,
    CODEC_TYPE_PCM_U32LE_PLANAR, CODEC_TYPE_PCM_U8, CODEC_TYPE_PCM_U8_PLANAR, CODEC_TYPE_VORBIS,
    CODEC_TYPE_WAVPACK,
};
use symphonia::core::formats::{FormatOptions, Packet};
use symphonia::core::units::TimeBase;

use crate::folder_cover::FolderImages;
use crate::raw_audio::{
    is_raw_surround_file, probe_raw_surround_technical_details, raw_surround_format_label,
    read_appended_apev2_text_metadata,
};

#[cfg(test)]
pub(crate) use cover_cache::tests::{encoded_picture, test_cache, write_wav_with_picture};
pub(crate) use cover_cache::{CoverCacheBinding, EmbeddedCoverCache};
#[cfg(test)]
pub(crate) use tests::{write_numbered_test_wave, write_tagged_test_wave};

#[derive(Debug, Clone, Default)]
pub struct TrackMetadata {
    pub(crate) video_token: Option<u64>,
    pub(crate) audio_tracks: Vec<crate::video::Track>,
    pub(crate) video_duration: Option<std::time::Duration>,
    pub source_path: Option<String>,
    pub title: String,
    pub artist: String,
    pub album: String,
    /// Empty when the file has no album artist tag.
    pub album_artist: String,
    pub genre: String,
    pub year: Option<i32>,
    pub track_number: Option<u32>,
    /// The tracks on the album as the tags say: a track total tag, such as
    /// `TRACKTOTAL` or `TOTALTRACKS`, or the second number of an "n/m"
    /// track number.
    pub track_total: Option<u32>,
    pub sample_rate_hz: Option<u32>,
    pub bitrate_kbps: Option<u32>,
    pub channels: Option<u8>,
    /// Speaker labels in the analysis decoder's native PCM channel order.
    pub channel_labels: Vec<String>,
    pub bit_depth: Option<u8>,
    pub format_label: String,
    pub current_bitrate_kbps: Option<u32>,
    pub bitrate_timeline_kbps: Vec<u16>,
    /// The folder's cover image, or else the file's embedded picture, as
    /// the library chooses it.
    pub cover_art_path: Option<String>,
    /// See [`crate::library::LibraryTrack::cover_stamp`].
    pub cover_art_stamp: u64,
    /// When the cover was chosen. A cover that the bridge learns of later,
    /// from a scan or artwork apply, is newer than this one.
    pub cover_read_at: crate::library::CoverReadAt,
    /// The size and time of the file, taken before it was read: a scan
    /// that reads the file in another state tells the bridge to read it
    /// again.
    pub(crate) file_fingerprint: Option<crate::library::TrackFileFingerprint>,
}

#[derive(Debug, Clone)]
pub enum MetadataEvent {
    /// Boxed, as it is far larger than the other events.
    Loaded(Box<TrackMetadata>),
    /// A request for this path was dropped unread: a newer request for
    /// another path came before the worker got to it. Sent before the
    /// newer read starts, and once per path.
    Superseded(PathBuf),
}

pub struct MetadataService {
    tx: Sender<(PathBuf, u32, u64)>,
}

impl MetadataService {
    #[must_use]
    pub fn new() -> (Self, Receiver<MetadataEvent>) {
        Self::spawn(|_| {})
    }

    /// A service that runs `before_read` on each path before reading it.
    #[cfg(test)]
    pub(crate) fn with_read_hook(
        before_read: impl Fn(&Path) + Send + 'static,
    ) -> (Self, Receiver<MetadataEvent>) {
        Self::spawn(before_read)
    }

    fn spawn(before_read: impl Fn(&Path) + Send + 'static) -> (Self, Receiver<MetadataEvent>) {
        let (req_tx, req_rx) = unbounded::<(PathBuf, u32, u64)>();
        let (event_tx, event_rx) = unbounded::<MetadataEvent>();

        crate::worker_thread::spawn_worker("ferrous-metadata", move || {
            run_metadata_worker(&req_rx, &event_tx, before_read);
        });

        (Self { tx: req_tx }, event_rx)
    }

    pub fn request(&self, path: PathBuf) {
        self.request_track(path, 0, 0);
    }
    pub(crate) fn request_track(&self, path: PathBuf, number: u32, token: u64) {
        let _ = self.tx.send((path, number, token));
    }
}

impl TrackMetadata {
    /// The album's track total to show with the track number: the tags'
    /// total, when there is a number and the total is not below it.
    #[must_use]
    pub fn shown_track_total(&self) -> Option<u32> {
        let number = self.track_number.filter(|number| *number > 0)?;
        self.track_total.filter(|total| *total >= number)
    }

    #[must_use]
    pub fn displayed_bitrate_kbps(&self, position_seconds: f64) -> Option<u32> {
        if position_seconds.is_finite() && position_seconds >= 0.0 {
            let index = floor_f64_to_usize(position_seconds)?;
            if let Some(value) = self.bitrate_timeline_kbps.get(index).copied() {
                if value > 0 {
                    return Some(u32::from(value));
                }
            }
        }
        self.current_bitrate_kbps.or(self.bitrate_kbps)
    }
}

fn run_metadata_worker(
    req_rx: &Receiver<(PathBuf, u32, u64)>,
    event_tx: &Sender<MetadataEvent>,
    before_read: impl Fn(&Path),
) {
    while let Ok((mut path, mut number, mut token)) = req_rx.recv() {
        let mut superseded = Vec::new();
        while let Ok((newer_path, n, t)) = req_rx.try_recv() {
            number = n;
            token = t;
            superseded.push(std::mem::replace(&mut path, newer_path));
        }
        // Only the newest request is read. Whoever asked for the others
        // learns that they were dropped, unless the path is read anyway.
        for (index, dropped) in superseded.iter().enumerate() {
            if *dropped != path && !superseded[..index].contains(dropped) {
                let _ = event_tx.send(MetadataEvent::Superseded(dropped.clone()));
            }
        }

        before_read(&path);
        let mut metadata = load_selected_metadata(&path, number, token);
        let _ = event_tx.send(MetadataEvent::Loaded(Box::new(metadata.clone())));
        metadata.channel_labels = crate::analysis::selected_channel_labels(&path, number);
        if !metadata.channel_labels.is_empty() {
            metadata.channels = u8::try_from(metadata.channel_labels.len()).ok();
            let _ = event_tx.send(MetadataEvent::Loaded(Box::new(metadata.clone())));
        }
        apply_technical_details(&path, &mut metadata, event_tx);

        if metadata.current_bitrate_kbps.is_none() {
            metadata.current_bitrate_kbps = metadata.bitrate_kbps;
        }
        let _ = event_tx.send(MetadataEvent::Loaded(Box::new(metadata)));
    }
}

/// The metadata of the file at `path`. A tag field the file lacks is left
/// empty: what stands in for it is the UI's to choose, and Last.fm must not
/// be sent a stand-in as the track's title or artist.
pub(crate) fn load_metadata_for_path(path: &Path) -> TrackMetadata {
    load_selected_metadata(path, 0, 0)
}

fn load_selected_metadata(path: &Path, number: u32, token: u64) -> TrackMetadata {
    let mut metadata = TrackMetadata {
        source_path: Some(path_key(path).into_owned()),
        ..TrackMetadata::default()
    };
    metadata.file_fingerprint = crate::library::track_file_fingerprint(path);
    // The folder image comes first, as in the library, so that artwork
    // applied to the folder shows in both.
    metadata.cover_read_at = crate::library::CoverReadAt::now();
    if let Some(Ok(images)) = path.parent().map(FolderImages::read) {
        metadata.cover_art_stamp = images.stamp();
        metadata.cover_art_path = images
            .into_cover()
            .map(|cover_path| cover_path.to_string_lossy().into_owned());
    }
    metadata.video_token = crate::video::is_video(path).then_some(token);
    #[cfg(feature = "gst")]
    let tags = if metadata.video_token.is_some() {
        FileTags::video(path, number, &mut metadata).ok()
    } else {
        FileTags::read(path).ok()
    };
    #[cfg(not(feature = "gst"))]
    let tags = FileTags::read(path).ok();
    if let Some(tagged) = tags {
        apply_file_tags(path, &tagged, &mut metadata);
        if let Some(track) = metadata.audio_tracks.iter().enumerate().find_map(|(i, t)| {
            ((number == 0 && t.default) || i + 1 == number as usize).then_some(t)
        }) {
            metadata.format_label.clone_from(&track.codec);
        }
        if metadata.cover_art_path.is_none() {
            metadata.cover_art_path = tagged
                .preferred()
                .and_then(|tag| tag.pictures().first())
                .and_then(|pic| EmbeddedCoverCache::shared()?.store(pic.data()))
                .map(|cover| cover.to_string_lossy().into_owned());
        }
    }
    apply_raw_surround_tags(path, &mut metadata);
    if metadata.format_label.is_empty() {
        metadata.format_label =
            format_label_from_extension(path.extension().and_then(|value| value.to_str()));
    }
    metadata
}

/// Fills in what the tags left out of `metadata`, which
/// [`load_metadata_for_path`] read from the file at `path`, by probing the
/// stream: all at once, where the metadata worker sends each step as it
/// comes.
pub(crate) fn apply_technical_details_at_once(path: &Path, metadata: &mut TrackMetadata) {
    // Nothing waits for the steps; sending to a channel without a receiver
    // drops them at once.
    let (event_tx, _) = unbounded();
    apply_technical_details(path, metadata, &event_tx);
}

/// The format label of a file that lofty reads as `file_type`, as the
/// status bar names it.
pub(crate) fn format_label_for(file_type: FileType, path: &Path) -> String {
    format_label_from_lofty_file_type(file_type, path.extension().and_then(|value| value.to_str()))
}

/// The format label of a file lofty cannot read, from its extension.
pub(crate) fn format_label_for_extension(path: &Path) -> String {
    format_label_from_extension(path.extension().and_then(|value| value.to_str()))
}

/// Containers that lofty cannot read. A single worker-side discovery
/// supplies both tags and stream properties.
pub(crate) fn uses_discoverer(path: &Path) -> bool {
    path.extension().is_some_and(|ext| {
        ["wma", "mka", "au"]
            .iter()
            .any(|name| ext.eq_ignore_ascii_case(name))
    })
}

pub(crate) fn apply_file_tags(path: &Path, tagged: &FileTags, metadata: &mut TrackMetadata) {
    let props = tagged.properties();
    metadata.sample_rate_hz = props.sample_rate();
    metadata.channels = props.channels();
    metadata.bit_depth = props.bit_depth();
    metadata.bitrate_kbps = props.audio_bitrate();
    metadata.current_bitrate_kbps = metadata.bitrate_kbps;
    metadata.format_label = tagged.format(path);

    let Some(tag) = tagged.preferred() else {
        return;
    };
    metadata.title = tag
        .title()
        .map_or_else(String::new, std::borrow::Cow::into_owned);
    metadata.artist = tag
        .artist()
        .map_or_else(String::new, std::borrow::Cow::into_owned);
    metadata.album = tag
        .album()
        .map_or_else(String::new, std::borrow::Cow::into_owned);
    tag.get_string(ItemKey::AlbumArtist)
        .unwrap_or_default()
        .clone_into(&mut metadata.album_artist);
    metadata.genre = tag
        .genre()
        .map_or_else(String::new, std::borrow::Cow::into_owned);
    metadata.year = tag.date().map(|value| i32::from(value.year));
    (metadata.track_number, metadata.track_total) = track_number_and_total(tag);
}

/// The track number and the album's track total of `tag`. Most formats
/// split an "n/m" track number when they are read; for one that keeps it
/// whole, the two numbers are read from it here.
fn track_number_and_total(tag: &lofty::tag::Tag) -> (Option<u32>, Option<u32>) {
    let (mut number, mut total) = (tag.track(), tag.track_total());
    if number.is_none() || total.is_none() {
        if let Some((pair_number, pair_total)) = tag
            .get_string(ItemKey::TrackNumber)
            .and_then(|value| value.split_once('/'))
        {
            number = number.or_else(|| pair_number.trim().parse().ok());
            total = total.or_else(|| pair_total.trim().parse().ok());
        }
    }
    (
        number.filter(|value| *value > 0),
        total.filter(|value| *value > 0),
    )
}

fn apply_raw_surround_tags(path: &Path, metadata: &mut TrackMetadata) {
    if !is_raw_surround_file(path) {
        return;
    }
    if let Some(tagged) = read_appended_apev2_text_metadata(path) {
        if let Some(title) = tagged.title {
            metadata.title = title;
        }
        if let Some(artist) = tagged.artist {
            metadata.artist = artist;
        }
        if let Some(album) = tagged.album {
            metadata.album = album;
        }
        if let Some(album_artist) = tagged.album_artist {
            metadata.album_artist = album_artist;
        }
        if let Some(genre) = tagged.genre {
            metadata.genre = genre;
        }
        metadata.year = tagged.year.or(metadata.year);
        metadata.track_number = tagged.track_no.or(metadata.track_number);
        metadata.track_total = tagged.track_total.or(metadata.track_total);
    }
}

fn apply_technical_details(
    path: &Path,
    metadata: &mut TrackMetadata,
    event_tx: &Sender<MetadataEvent>,
) {
    if is_raw_surround_file(path) {
        if let Some(details) = probe_raw_surround_technical_details(path) {
            if !details.format_label.is_empty() {
                metadata.format_label = details.format_label;
            }
            metadata.sample_rate_hz = metadata.sample_rate_hz.or(details.sample_rate_hz);
            metadata.channels = metadata.channels.or(details.channels);
            metadata.bit_depth = metadata.bit_depth.or(details.bit_depth);
            metadata.bitrate_kbps = metadata.bitrate_kbps.or(details.bitrate_kbps);
            metadata.current_bitrate_kbps = details
                .current_bitrate_kbps
                .or(metadata.current_bitrate_kbps)
                .or(metadata.bitrate_kbps);
            let _ = event_tx.send(MetadataEvent::Loaded(Box::new(metadata.clone())));
        }
        return;
    }

    if crate::video::is_video(path)
        || uses_discoverer(path)
        || !needs_stream_details_probe(metadata)
    {
        metadata.current_bitrate_kbps = metadata.current_bitrate_kbps.or(metadata.bitrate_kbps);
        return;
    }

    if let Some(details) = probe_stream_details(path) {
        if !details.format_label.is_empty() {
            metadata.format_label = details.format_label;
        }
        metadata.sample_rate_hz = metadata.sample_rate_hz.or(details.sample_rate_hz);
        metadata.channels = metadata.channels.or(details.channels);
        metadata.bit_depth = metadata.bit_depth.or(details.bit_depth);
        metadata.bitrate_kbps = metadata.bitrate_kbps.or(details.bitrate_kbps);
        metadata.current_bitrate_kbps = details.current_bitrate_kbps;
        metadata.bitrate_timeline_kbps = details.bitrate_timeline_kbps;
        let _ = event_tx.send(MetadataEvent::Loaded(Box::new(metadata.clone())));
    }
}

fn needs_stream_details_probe(metadata: &TrackMetadata) -> bool {
    metadata.sample_rate_hz.is_none()
        || metadata.channels.is_none()
        || metadata.bitrate_kbps.is_none()
        || metadata.current_bitrate_kbps.is_none()
        || metadata.format_label.is_empty()
}

#[derive(Debug, Clone, Default)]
struct StreamTechnicalDetails {
    format_label: String,
    sample_rate_hz: Option<u32>,
    bitrate_kbps: Option<u32>,
    channels: Option<u8>,
    bit_depth: Option<u8>,
    current_bitrate_kbps: Option<u32>,
    bitrate_timeline_kbps: Vec<u16>,
}

fn u64_to_f64(value: u64) -> f64 {
    value.to_string().parse::<f64>().unwrap_or(f64::MAX)
}

fn usize_to_f64(value: usize) -> f64 {
    value.to_string().parse::<f64>().unwrap_or(f64::MAX)
}

fn floor_f64_to_usize(value: f64) -> Option<usize> {
    if !value.is_finite() || value < 0.0 {
        return None;
    }
    value.floor().to_string().parse::<usize>().ok()
}

fn round_f64_to_u32(value: f64) -> Option<u32> {
    if !value.is_finite() || value < 0.0 {
        return None;
    }
    value
        .round()
        .clamp(0.0, f64::from(u32::MAX))
        .to_string()
        .parse::<u32>()
        .ok()
}

fn round_f64_to_u16(value: f64) -> u16 {
    value
        .round()
        .clamp(0.0, f64::from(u16::MAX))
        .to_string()
        .parse::<u16>()
        .unwrap_or(u16::MAX)
}

fn probe_stream_details(track_path: &Path) -> Option<StreamTechnicalDetails> {
    let file = File::open(track_path).ok()?;
    let mut format =
        crate::analysis::format_probe::probe_format(Box::new(file), FormatOptions::default())
            .ok()?;

    let track = format.default_track()?;
    let track_id = track.id;
    let codec = track.codec_params.codec;
    let sample_rate_hz = track.codec_params.sample_rate;
    let time_base = track.codec_params.time_base;
    let n_frames = track.codec_params.n_frames;
    let channels = track
        .codec_params
        .channels
        .as_ref()
        .and_then(|value| u8::try_from(value.count()).ok());
    let bit_depth = track
        .codec_params
        .bits_per_sample
        .or(track.codec_params.bits_per_coded_sample)
        .and_then(|value| u8::try_from(value).ok());
    let mut bucket_bytes = Vec::<f64>::new();
    let mut total_bytes = 0u64;

    loop {
        let packet = match format.next_packet() {
            Ok(packet) => packet,
            Err(symphonia::core::errors::Error::IoError(err))
                if err.kind() == ErrorKind::UnexpectedEof =>
            {
                break;
            }
            Err(symphonia::core::errors::Error::ResetRequired | _) => break,
        };

        if packet.track_id() != track_id {
            continue;
        }

        total_bytes =
            total_bytes.saturating_add(u64::try_from(packet.buf().len()).unwrap_or(u64::MAX));
        if let Some(tb) = time_base {
            accumulate_packet_bitrate_bytes(&mut bucket_bytes, tb, &packet);
        }
    }

    let mut details = StreamTechnicalDetails {
        format_label: codec_label(codec).map_or_else(
            || format_label_from_extension(track_path.extension().and_then(|value| value.to_str())),
            str::to_string,
        ),
        sample_rate_hz,
        bitrate_kbps: None,
        channels,
        bit_depth,
        current_bitrate_kbps: None,
        bitrate_timeline_kbps: Vec::new(),
    };

    if !bucket_bytes.is_empty() {
        details.bitrate_timeline_kbps = bucket_bytes
            .into_iter()
            .map(bytes_to_kbps)
            .collect::<Vec<_>>();
        details.current_bitrate_kbps = details
            .bitrate_timeline_kbps
            .first()
            .copied()
            .filter(|value| *value > 0)
            .map(u32::from);
    }

    if total_bytes > 0 {
        if let (Some(tb), Some(frame_count)) = (time_base, n_frames) {
            let duration = tb.calc_time(frame_count);
            let seconds = time_to_seconds(duration);
            if seconds > 0.0 {
                details.bitrate_kbps =
                    round_f64_to_u32((u64_to_f64(total_bytes) * 8.0) / seconds / 1000.0);
            }
        }
    }

    Some(details)
}

fn accumulate_packet_bitrate_bytes(
    bucket_bytes: &mut Vec<f64>,
    time_base: TimeBase,
    packet: &Packet,
) {
    let start = time_to_seconds(time_base.calc_time(packet.ts()));
    let duration_ticks = packet.dur().max(1);
    let end = time_to_seconds(time_base.calc_time(packet.ts().saturating_add(duration_ticks)));
    let byte_len = usize_to_f64(packet.buf().len());

    if !start.is_finite() || !end.is_finite() || byte_len <= 0.0 {
        return;
    }

    let packet_end = if end > start { end } else { start + 0.001 };
    let total_span = packet_end - start;
    let mut cursor = start;

    while cursor < packet_end {
        let Some(bucket_index) = floor_f64_to_usize(cursor.max(0.0)) else {
            break;
        };
        let bucket_end = usize_to_f64(bucket_index.saturating_add(1)).min(packet_end);
        let share = ((bucket_end - cursor) / total_span).clamp(0.0, 1.0);
        if bucket_bytes.len() <= bucket_index {
            bucket_bytes.resize(bucket_index + 1, 0.0);
        }
        bucket_bytes[bucket_index] += byte_len * share;
        cursor = bucket_end;
    }
}

fn time_to_seconds(time: symphonia::core::units::Time) -> f64 {
    u64_to_f64(time.seconds) + time.frac
}

fn bytes_to_kbps(bytes: f64) -> u16 {
    round_f64_to_u16((bytes * 8.0) / 1000.0)
}

fn format_label_from_lofty_file_type(file_type: FileType, extension: Option<&str>) -> String {
    match file_type {
        FileType::Aac => "AAC".to_string(),
        FileType::Aiff => "AIFF".to_string(),
        FileType::Flac => "FLAC".to_string(),
        FileType::Opus => "Opus".to_string(),
        FileType::Vorbis => "Vorbis".to_string(),
        FileType::Wav => "WAV".to_string(),
        FileType::WavPack => "WavPack".to_string(),
        _ => format_label_from_extension(extension),
    }
}

fn format_label_from_extension(extension: Option<&str>) -> String {
    match extension
        .unwrap_or_default()
        .trim()
        .to_ascii_lowercase()
        .as_str()
    {
        "ac3" => raw_surround_format_label(Path::new("a.ac3")),
        "aif" | "aiff" | "aifc" | "afc" => "AIFF".to_string(),
        "alac" => "ALAC".to_string(),
        "dts" => raw_surround_format_label(Path::new("a.dts")),
        "flac" => "FLAC".to_string(),
        "aac" | "m4a" | "m4b" | "m4p" | "m4r" => "AAC".to_string(),
        "mp1" => "MP1".to_string(),
        "mp2" => "MP2".to_string(),
        "mp3" => "MP3".to_string(),
        "ogg" | "mogg" => "Vorbis".to_string(),
        "opus" => "Opus".to_string(),
        "wav" | "wave" => "WAV".to_string(),
        "wv" => "WavPack".to_string(),
        other if !other.is_empty() => other.to_ascii_uppercase(),
        _ => String::new(),
    }
}

fn codec_label(codec: CodecType) -> Option<&'static str> {
    match codec {
        CODEC_TYPE_AAC => Some("AAC"),
        CODEC_TYPE_ALAC => Some("ALAC"),
        CODEC_TYPE_FLAC => Some("FLAC"),
        CODEC_TYPE_MP1 => Some("MP1"),
        CODEC_TYPE_MP2 => Some("MP2"),
        CODEC_TYPE_MP3 => Some("MP3"),
        CODEC_TYPE_OPUS => Some("Opus"),
        CODEC_TYPE_VORBIS => Some("Vorbis"),
        CODEC_TYPE_WAVPACK => Some("WavPack"),
        CODEC_TYPE_PCM_ALAW
        | CODEC_TYPE_PCM_F32BE
        | CODEC_TYPE_PCM_F32LE
        | CODEC_TYPE_PCM_F64BE
        | CODEC_TYPE_PCM_F64LE
        | CODEC_TYPE_PCM_MULAW
        | CODEC_TYPE_PCM_S16BE
        | CODEC_TYPE_PCM_S16BE_PLANAR
        | CODEC_TYPE_PCM_S16LE
        | CODEC_TYPE_PCM_S16LE_PLANAR
        | CODEC_TYPE_PCM_S24BE
        | CODEC_TYPE_PCM_S24BE_PLANAR
        | CODEC_TYPE_PCM_S24LE
        | CODEC_TYPE_PCM_S24LE_PLANAR
        | CODEC_TYPE_PCM_S32BE
        | CODEC_TYPE_PCM_S32BE_PLANAR
        | CODEC_TYPE_PCM_S32LE
        | CODEC_TYPE_PCM_S32LE_PLANAR
        | CODEC_TYPE_PCM_S8
        | CODEC_TYPE_PCM_S8_PLANAR
        | CODEC_TYPE_PCM_U16BE
        | CODEC_TYPE_PCM_U16BE_PLANAR
        | CODEC_TYPE_PCM_U16LE
        | CODEC_TYPE_PCM_U16LE_PLANAR
        | CODEC_TYPE_PCM_U24BE
        | CODEC_TYPE_PCM_U24BE_PLANAR
        | CODEC_TYPE_PCM_U24LE
        | CODEC_TYPE_PCM_U24LE_PLANAR
        | CODEC_TYPE_PCM_U32BE
        | CODEC_TYPE_PCM_U32BE_PLANAR
        | CODEC_TYPE_PCM_U32LE
        | CODEC_TYPE_PCM_U32LE_PLANAR
        | CODEC_TYPE_PCM_U8
        | CODEC_TYPE_PCM_U8_PLANAR => Some("PCM"),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::{
        bytes_to_kbps, encoded_picture, format_label_from_extension, load_metadata_for_path,
        needs_stream_details_probe, probe_stream_details, run_metadata_worker, test_cache,
        track_number_and_total, write_wav_with_picture, CoverCacheBinding, EmbeddedCoverCache,
        MetadataEvent, MetadataService, TrackMetadata,
    };
    use crate::raw_audio::write_test_apev2_file;
    use std::path::{Path, PathBuf};
    use std::time::{Duration, SystemTime, UNIX_EPOCH};

    fn metadata_test_path(name: &str, ext: &str) -> PathBuf {
        // Tests run in parallel, and two can ask in the same nanosecond:
        // the count keeps their names apart.
        static NEXT_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let mut path = std::env::temp_dir();
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|value| value.as_nanos())
            .unwrap_or(0);
        path.push(format!(
            "ferrous-metadata-{name}-{}-{nanos}-{}.{ext}",
            std::process::id(),
            NEXT_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
        ));
        path
    }

    #[test]
    fn format_label_prefers_user_facing_names() {
        assert_eq!(format_label_from_extension(Some("mp3")), "MP3");
        assert_eq!(format_label_from_extension(Some("flac")), "FLAC");
        assert_eq!(format_label_from_extension(Some("m4a")), "AAC");
        assert_eq!(format_label_from_extension(Some("ac3")), "AC3");
        assert_eq!(format_label_from_extension(Some("dts")), "DTS");
    }

    #[test]
    fn displayed_bitrate_uses_timeline_before_fallback() {
        let metadata = TrackMetadata {
            bitrate_kbps: Some(320),
            current_bitrate_kbps: Some(280),
            bitrate_timeline_kbps: vec![905, 777],
            ..TrackMetadata::default()
        };
        assert_eq!(metadata.displayed_bitrate_kbps(0.2), Some(905));
        assert_eq!(metadata.displayed_bitrate_kbps(1.4), Some(777));
        assert_eq!(metadata.displayed_bitrate_kbps(9.0), Some(280));
    }

    #[test]
    fn kbps_rounding_matches_expected_values() {
        assert_eq!(bytes_to_kbps(113_125.0), 905);
    }

    #[test]
    fn skips_stream_probe_when_basic_technical_details_are_already_known() {
        let metadata = TrackMetadata {
            sample_rate_hz: Some(96_000),
            bitrate_kbps: Some(4_608),
            channels: Some(6),
            current_bitrate_kbps: Some(4_608),
            format_label: "FLAC".to_string(),
            ..TrackMetadata::default()
        };

        assert!(!needs_stream_details_probe(&metadata));
    }

    #[test]
    fn probes_stream_when_core_technical_details_are_missing() {
        let metadata = TrackMetadata {
            sample_rate_hz: Some(44_100),
            channels: Some(2),
            format_label: "MP3".to_string(),
            ..TrackMetadata::default()
        };

        assert!(needs_stream_details_probe(&metadata));
    }

    #[test]
    fn metadata_service_reads_appended_apev2_for_raw_surround_files() {
        let path = metadata_test_path("apev2", "ac3");
        write_test_apev2_file(
            &path,
            &[
                ("Title", "Harvest"),
                ("Artist", "Opeth"),
                ("Album", "In Live Concert at the Royal Albert Hall"),
                ("Album Artist", "Opeth Live"),
                ("Genre", "Progressive death metal"),
                ("Year", "2010"),
                ("Track", "03/8"),
            ],
            true,
        );

        let (service, rx) = MetadataService::new();
        service.request(path.clone());

        let mut seen = None;
        for _ in 0..3 {
            let event = rx
                .recv_timeout(Duration::from_secs(2))
                .expect("metadata event");
            let MetadataEvent::Loaded(metadata) = event else {
                panic!("a single request is never dropped: {event:?}");
            };
            if metadata.title == "Harvest" {
                seen = Some(metadata);
                break;
            }
        }

        let metadata = seen.expect("raw metadata");
        assert_eq!(metadata.title, "Harvest");
        assert_eq!(metadata.artist, "Opeth");
        assert_eq!(metadata.album, "In Live Concert at the Royal Albert Hall");
        assert_eq!(metadata.album_artist, "Opeth Live");
        assert_eq!(metadata.genre, "Progressive death metal");
        assert_eq!(metadata.year, Some(2010));
        assert_eq!(metadata.format_label, "AC3");
        assert_eq!(metadata.track_number, Some(3));
        assert_eq!(metadata.track_total, Some(8));

        let _ = std::fs::remove_file(path);
    }

    #[test]
    fn track_total_comes_from_a_track_total_tag() {
        use lofty::ogg::VorbisComments;
        use lofty::tag::Tag;

        for key in ["TRACKTOTAL", "TOTALTRACKS"] {
            let mut comments = VorbisComments::default();
            comments.insert("TRACKNUMBER".into(), "2".into());
            comments.insert(key.into(), "8".into());
            assert_eq!(
                track_number_and_total(&Tag::from(comments)),
                (Some(2), Some(8)),
                "{key}"
            );
        }
    }

    #[test]
    fn track_total_comes_from_a_track_number_kept_as_a_pair() {
        use lofty::prelude::ItemKey;
        use lofty::tag::{Tag, TagType};

        let mut tag = Tag::new(TagType::Id3v2);
        tag.insert_text(ItemKey::TrackNumber, "2/8".into());
        assert_eq!(track_number_and_total(&tag), (Some(2), Some(8)));
    }

    #[test]
    fn track_total_is_unknown_without_a_total_tag() {
        use lofty::prelude::{Accessor, ItemKey};
        use lofty::tag::{Tag, TagType};

        let mut tag = Tag::new(TagType::Id3v2);
        tag.set_track(2);
        assert_eq!(track_number_and_total(&tag), (Some(2), None));
        // A zero is no total, nor is text that is not a number.
        tag.insert_text(ItemKey::TrackNumber, "2/0".into());
        assert_eq!(track_number_and_total(&tag), (Some(2), None));
        tag.insert_text(ItemKey::TrackNumber, "A2/side".into());
        assert_eq!(track_number_and_total(&tag), (None, None));
    }

    #[test]
    fn metadata_reads_an_n_of_m_track_number_from_the_file() {
        use lofty::config::WriteOptions;
        use lofty::prelude::{Accessor, ItemKey};
        use lofty::tag::{Tag, TagExt, TagType};

        let path = metadata_test_path("track-total", "wav");
        write_test_wave(&path);
        // ID3v2 keeps the two in one frame, as "2/8".
        let mut tag = Tag::new(TagType::Id3v2);
        tag.set_track(2);
        tag.set_track_total(8);
        tag.save_to_path(&path, WriteOptions::new())
            .expect("tag fixture");
        let bytes = std::fs::read(&path).expect("read tagged fixture");
        assert!(bytes.windows(3).any(|window| window == b"2/8"));

        let metadata = load_metadata_for_path(&path);
        assert_eq!(metadata.track_number, Some(2));
        assert_eq!(metadata.track_total, Some(8));

        let mut numbered = Tag::new(TagType::Id3v2);
        numbered.insert_text(ItemKey::TrackNumber, "2".into());
        numbered
            .save_to_path(&path, WriteOptions::new())
            .expect("retag fixture");
        let metadata = load_metadata_for_path(&path);
        assert_eq!(metadata.track_number, Some(2));
        assert_eq!(metadata.track_total, None);

        let _ = std::fs::remove_file(path);
    }

    /// A short wave file with an ID3v2 tag that holds the given fields
    /// and an album, and lacks the fields given as `None`.
    pub(crate) fn write_tagged_test_wave(path: &Path, title: Option<&str>, artist: Option<&str>) {
        use lofty::config::WriteOptions;
        use lofty::prelude::Accessor;
        use lofty::tag::{Tag, TagExt, TagType};

        write_test_wave(path);
        let mut tag = Tag::new(TagType::Id3v2);
        if let Some(title) = title {
            tag.set_title(title.to_owned());
        }
        if let Some(artist) = artist {
            tag.set_artist(artist.to_owned());
        }
        tag.set_album("Fixture Album".to_owned());
        tag.set_track(1);
        tag.save_to_path(path, WriteOptions::new())
            .expect("tag fixture");
    }

    #[test]
    fn metadata_leaves_the_fields_a_tag_lacks_empty() {
        let path = metadata_test_path("missing-fields", "wav");
        write_tagged_test_wave(&path, None, None);

        let metadata = load_metadata_for_path(&path);
        assert!(metadata.title.is_empty(), "{:?}", metadata.title);
        assert!(metadata.artist.is_empty(), "{:?}", metadata.artist);
        assert_eq!(metadata.album, "Fixture Album");
        assert_eq!(metadata.track_number, Some(1));

        let mut tag = lofty::tag::Tag::new(lofty::tag::TagType::Id3v2);
        lofty::prelude::Accessor::set_genre(&mut tag, "Fixture Genre".to_owned());
        lofty::tag::TagExt::save_to_path(&tag, &path, lofty::config::WriteOptions::new())
            .expect("retag fixture");
        let metadata = load_metadata_for_path(&path);
        assert!(metadata.album.is_empty(), "{:?}", metadata.album);
        assert_eq!(metadata.genre, "Fixture Genre");

        let _ = std::fs::remove_file(path);
    }

    #[test]
    fn metadata_of_an_untagged_file_has_no_title() {
        let path = metadata_test_path("untagged", "wav");
        write_test_wave(&path);

        let metadata = load_metadata_for_path(&path);
        assert!(metadata.title.is_empty(), "{:?}", metadata.title);
        assert!(metadata.artist.is_empty());
        assert!(metadata.album.is_empty());
        assert_eq!(metadata.format_label, "WAV");

        let _ = std::fs::remove_file(path);
    }

    /// A short wave file whose ID3v2 tag numbers it `number` of `total`.
    pub(crate) fn write_numbered_test_wave(path: &Path, number: u32, total: u32) {
        use lofty::config::WriteOptions;
        use lofty::prelude::Accessor;
        use lofty::tag::{Tag, TagExt, TagType};

        write_test_wave(path);
        let mut tag = Tag::new(TagType::Id3v2);
        tag.set_track(number);
        tag.set_track_total(total);
        tag.save_to_path(path, WriteOptions::new())
            .expect("tag fixture");
    }

    /// A short mono PCM wave file with no tags.
    fn write_test_wave(path: &Path) {
        let mut wave = Vec::new();
        wave.extend_from_slice(b"RIFF");
        wave.extend_from_slice(&2036_u32.to_le_bytes());
        wave.extend_from_slice(b"WAVEfmt ");
        wave.extend_from_slice(&16_u32.to_le_bytes());
        wave.extend_from_slice(&1_u16.to_le_bytes());
        wave.extend_from_slice(&1_u16.to_le_bytes());
        wave.extend_from_slice(&1000_u32.to_le_bytes());
        wave.extend_from_slice(&2000_u32.to_le_bytes());
        wave.extend_from_slice(&2_u16.to_le_bytes());
        wave.extend_from_slice(&16_u16.to_le_bytes());
        wave.extend_from_slice(b"data");
        wave.extend_from_slice(&2000_u32.to_le_bytes());
        wave.resize(2044, 0);
        std::fs::write(path, &wave).expect("write wave fixture");
    }

    #[test]
    fn metadata_reads_album_artist_separately_from_track_artist() {
        use lofty::config::WriteOptions;
        use lofty::prelude::{Accessor, ItemKey};
        use lofty::tag::{Tag, TagExt, TagType};

        let path = metadata_test_path("album-artist", "wav");
        write_test_wave(&path);
        let mut tag = Tag::new(TagType::Id3v2);
        tag.set_artist("Soloist".into());
        tag.insert_text(ItemKey::AlbumArtist, "Orchestra".into());
        tag.save_to_path(&path, WriteOptions::new())
            .expect("tag fixture");

        let metadata = load_metadata_for_path(&path);
        assert_eq!(metadata.artist, "Soloist");
        assert_eq!(metadata.album_artist, "Orchestra");

        let mut untagged = Tag::new(TagType::Id3v2);
        untagged.set_artist("Soloist".into());
        untagged
            .save_to_path(&path, WriteOptions::new())
            .expect("retag fixture");
        assert!(load_metadata_for_path(&path).album_artist.is_empty());

        let _ = std::fs::remove_file(path);
    }

    #[test]
    fn folder_cover_uses_the_library_cover_choice() {
        let dir = metadata_test_path("folder-cover", "d");
        std::fs::create_dir_all(&dir).expect("create fixture dir");
        let track = dir.join("01.flac");
        std::fs::write(&track, b"not audio").expect("write track fixture");
        let back = encoded_picture(30, image::ImageFormat::Jpeg);
        let front = encoded_picture(31, image::ImageFormat::Png);
        std::fs::write(dir.join("back.jpg"), &back).expect("write back scan");
        std::fs::write(dir.join("Front.PNG"), &front).expect("write front cover");

        let metadata = load_metadata_for_path(&track);

        let expected = dir.join("Front.PNG");
        assert_eq!(metadata.cover_art_path.as_deref(), expected.to_str());

        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn now_playing_prefers_the_folder_image_over_the_embedded_picture_like_the_library() {
        let dir = metadata_test_path("folder-first", "d");
        std::fs::create_dir_all(&dir).expect("create fixture dir");
        let track = dir.join("01.wav");
        write_wav_with_picture(&track, &encoded_picture(40, image::ImageFormat::Png));
        let cover = dir.join("cover.jpg");
        std::fs::write(&cover, encoded_picture(41, image::ImageFormat::Jpeg))
            .expect("write folder cover");

        let metadata = load_metadata_for_path(&track);

        assert_eq!(metadata.cover_art_path.as_deref(), cover.to_str());
        let indexed = crate::library::read_track_info(&track);
        assert_eq!(
            (
                metadata.cover_art_path.unwrap_or_default(),
                metadata.cover_art_stamp
            ),
            (indexed.cover_path, indexed.cover_stamp),
            "now-playing and the library choose the same cover"
        );
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn embedded_cover_is_cached_with_its_original_bytes() {
        let dir = metadata_test_path("embedded-cover", "d");
        std::fs::create_dir_all(&dir).expect("create fixture dir");
        let track = dir.join("01.wav");
        let picture = encoded_picture(20, image::ImageFormat::Png);
        write_wav_with_picture(&track, &picture);

        let first = load_metadata_for_path(&track);
        let second = load_metadata_for_path(&track);

        let cache = EmbeddedCoverCache::shared().expect("test cache directory");
        let entry = cache
            .dir()
            .join(format!("{:x}.png", md5::compute(&picture)));
        let entry = entry.to_string_lossy().into_owned();
        assert_eq!(first.cover_art_path.as_deref(), Some(entry.as_str()));
        assert_eq!(second.cover_art_path, first.cover_art_path);
        assert_eq!(std::fs::read(&entry).expect("read cache entry"), picture);

        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn a_late_read_stores_its_cover_in_the_cache_of_the_bridge_that_asked() {
        let dir = metadata_test_path("late-read", "d");
        std::fs::create_dir_all(&dir).expect("create fixture dir");
        let track = dir.join("01.wav");
        let picture = encoded_picture(50, image::ImageFormat::Png);
        write_wav_with_picture(&track, &picture);
        let first: &'static EmbeddedCoverCache = Box::leak(Box::new(test_cache("late-first")));
        let second: &'static EmbeddedCoverCache = Box::leak(Box::new(test_cache("late-second")));

        // The first bridge's read of the track stalls.
        let (reading_tx, reading) = crossbeam_channel::bounded::<()>(1);
        let (release, release_rx) = crossbeam_channel::bounded::<()>(1);
        let (service, events) = {
            let _covers = CoverCacheBinding::bound_to(first).enter();
            MetadataService::with_read_hook(move |_| {
                let _ = reading_tx.send(());
                let _ = release_rx.recv();
            })
        };
        service.request(track.clone());
        reading
            .recv_timeout(Duration::from_secs(10))
            .expect("the read starts");

        // That bridge shuts down, and another starts with a cache of its own
        // before the read goes on.
        drop(service);
        let _covers = CoverCacheBinding::bound_to(second).enter();
        let (_newer_service, _newer_events) = MetadataService::new();
        release.send(()).expect("release the read");

        let mut cover = None;
        while let Ok(MetadataEvent::Loaded(metadata)) = events.recv_timeout(Duration::from_secs(10))
        {
            cover = metadata.cover_art_path;
        }
        let entry = first
            .dir()
            .join(format!("{:x}.png", md5::compute(&picture)));
        assert_eq!(cover.as_deref(), entry.to_str());
        assert!(entry.is_file());
        assert!(
            !second.dir().exists(),
            "the newer bridge's cache holds the earlier bridge's cover"
        );

        let _ = std::fs::remove_dir_all(dir);
        let _ = std::fs::remove_dir_all(first.dir().parent().expect("cache root"));
    }

    #[test]
    fn the_worker_reports_the_requests_it_drops_for_a_newer_one() {
        let dir = metadata_test_path("superseded", "d");
        std::fs::create_dir_all(&dir).expect("create fixture dir");
        let (first, second, newest) = (dir.join("01.wav"), dir.join("02.wav"), dir.join("03.wav"));
        write_numbered_test_wave(&newest, 3, 3);
        let (request_tx, request_rx) = crossbeam_channel::unbounded();
        let (event_tx, event_rx) = crossbeam_channel::unbounded();
        // All queued while the worker is busy: only the newest is read.
        for path in [&first, &second, &first, &newest, &newest] {
            request_tx
                .send((path.clone(), 0, 0))
                .expect("queue request");
        }
        drop(request_tx);
        run_metadata_worker(&request_rx, &event_tx, |_| {});
        drop(event_tx);

        let events = event_rx.iter().collect::<Vec<_>>();
        let superseded = events
            .iter()
            .map_while(|event| match event {
                MetadataEvent::Superseded(path) => Some(path.clone()),
                MetadataEvent::Loaded(_) => None,
            })
            .collect::<Vec<_>>();
        // Once each, before the newer read, and never the path it reads.
        assert_eq!(superseded, vec![first, second]);
        let rest = &events[superseded.len()..];
        assert!(!rest.is_empty());
        for event in rest {
            let MetadataEvent::Loaded(metadata) = event else {
                panic!("a dropped request reported after the read: {event:?}");
            };
            assert_eq!(metadata.source_path.as_deref(), newest.to_str());
        }

        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn track_change_finds_covers_without_decoding_them() {
        // A flat picture this size compresses to a few kilobytes but decodes
        // to 16 MiB of RGBA, far more than the rest of a track change asks for.
        const SIDE: u32 = 2048;
        let decoded_bytes = usize::try_from(SIDE * SIDE * 4).expect("picture size");
        let mut cursor = std::io::Cursor::new(Vec::new());
        image::DynamicImage::ImageRgb8(image::RgbImage::from_pixel(
            SIDE,
            SIDE,
            image::Rgb([40, 80, 120]),
        ))
        .write_to(&mut cursor, image::ImageFormat::Png)
        .expect("encode picture");
        let picture = cursor.into_inner();

        let dir = metadata_test_path("no-cover-decode", "d");
        // A folder image comes before an embedded picture, so the embedded
        // track has a folder of its own.
        let embedded_dir = dir.join("embedded");
        std::fs::create_dir_all(&embedded_dir).expect("create fixture dir");
        let embedded = embedded_dir.join("01.wav");
        write_wav_with_picture(&embedded, &picture);
        let folder_only = dir.join("02.flac");
        std::fs::write(&folder_only, b"not audio").expect("write track fixture");
        std::fs::write(dir.join("cover.png"), &picture).expect("write folder cover");
        let cache = EmbeddedCoverCache::shared().expect("test cache directory");
        let cached = cache
            .dir()
            .join(format!("{:x}.png", md5::compute(&picture)));

        for (track, expected_cover) in [(&embedded, cached), (&folder_only, dir.join("cover.png"))]
        {
            let (request_tx, request_rx) = crossbeam_channel::unbounded();
            let (event_tx, event_rx) = crossbeam_channel::unbounded();
            request_tx
                .send((track.clone(), 0, 0))
                .expect("queue request");
            drop(request_tx);

            // Run the worker loop on this thread so the allocator counts it.
            let before = crate::test_alloc::allocated_bytes();
            run_metadata_worker(&request_rx, &event_tx, |_| {});
            let allocated = crate::test_alloc::allocated_bytes() - before;

            let Some(MetadataEvent::Loaded(metadata)) = event_rx.try_iter().last() else {
                panic!("no final metadata for {track:?}");
            };
            assert_eq!(
                metadata.cover_art_path.as_deref(),
                expected_cover.to_str(),
                "{track:?}"
            );
            assert!(
                allocated < decoded_bytes,
                "{track:?}: a track change allocated {allocated} bytes"
            );
        }

        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn metadata_service_keeps_raw_dts_format_label() {
        let path = metadata_test_path("dts-format", "dts");
        write_test_apev2_file(&path, &[("Title", "The Leper Affinity")], true);

        let (service, rx) = MetadataService::new();
        service.request(path.clone());
        // The worker loads the queued request, then ends, which closes the
        // events after the request's final metadata.
        drop(service);

        let mut final_metadata = None;
        loop {
            match rx.recv_timeout(Duration::from_secs(20)) {
                Ok(MetadataEvent::Loaded(metadata)) => final_metadata = Some(metadata),
                Ok(MetadataEvent::Superseded(path)) => {
                    panic!("a single request is never dropped: {path:?}")
                }
                Err(crossbeam_channel::RecvTimeoutError::Disconnected) => break,
                Err(crossbeam_channel::RecvTimeoutError::Timeout) => {
                    panic!("the metadata worker did not finish")
                }
            }
        }

        let metadata = final_metadata.expect("final metadata");
        assert_eq!(metadata.format_label, "DTS");

        let _ = std::fs::remove_file(path);
    }

    /// A WavPack file made from a WAV file keeps the WAV header in its
    /// first block. The probe of what the tags leave out must not take it
    /// for a WAV file and give the bitrate and format of PCM.
    #[test]
    fn a_wav_header_inside_another_format_is_not_probed_as_wav() {
        let wave_path = metadata_test_path("wave-probe", "wav");
        write_test_wave(&wave_path);
        let wave = std::fs::read(&wave_path).expect("read wave fixture");
        let details = probe_stream_details(&wave_path).expect("a WAV file");
        assert_eq!(details.format_label, "PCM");
        assert_eq!(details.sample_rate_hz, Some(1000));

        // A WavPack block header and the start of its first sub-block.
        let mut wavpack = b"wvpk".to_vec();
        wavpack.resize(34, 0x11);
        wavpack.extend_from_slice(&wave);
        let wavpack_path = metadata_test_path("wavpack-probe", "wv");
        std::fs::write(&wavpack_path, wavpack).expect("write wavpack fixture");
        assert!(probe_stream_details(&wavpack_path).is_none());

        let _ = std::fs::remove_file(wave_path);
        let _ = std::fs::remove_file(wavpack_path);
    }
}
