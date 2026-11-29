// SPDX-License-Identifier: GPL-3.0-or-later

//! What the Properties dialog shows: the details of one track's file, or a
//! summary of a set of tracks, such as an album, an artist, a library
//! folder, the whole library or several selected items.
//!
//! Every item other than a track stands for the library's tracks under it,
//! as the library's tree groups them, and a set of items for all their
//! tracks, each counted once. A request is read on a worker of the UI's,
//! from the files and from the library's database, and never on the UI or
//! bridge thread.

use std::borrow::Borrow;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io::ErrorKind;
use std::path::{Component, Path, PathBuf};
use std::time::UNIX_EPOCH;

use lofty::file::{AudioFile, FileType, TaggedFile, TaggedFileExt};
use lofty::prelude::{Accessor, ItemKey};
use rusqlite::Connection;
use serde::{Deserialize, Serialize};

use crate::frontend_bridge::library_tree::{root_row_key, track_ancestor_keys};
use crate::frontend_bridge::ResolvedFile;
use crate::library::{LibraryRoot, LibraryTrack, TrackSummary};
use crate::playback::replay_gain::{parse_r128_comment, r128_to_replay_gain_db};
use crate::raw_audio::{is_raw_surround_file, probe_raw_surround_technical_details};

/// How many folders and unreadable files a summary names; it counts them
/// all.
const LISTED_LIMIT: usize = 50;

/// How many tracks the library's tree places between checks for
/// cancellation.
const CANCEL_CHECK_INTERVAL: usize = 1024;

/// What the dialog asks about.
#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct PropertiesRequest {
    items: Vec<PropertiesItem>,
}

/// One item of a request.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
#[serde(tag = "kind", rename_all = "camelCase")]
pub(crate) enum PropertiesItem {
    /// A file, in the library or not.
    Track { path: String },
    /// A row of the library's tree other than a track's, by its key: a
    /// library folder's, an artist's, an album's or an album subfolder's.
    Row { key: String },
    /// The whole library.
    Library,
}

impl PropertiesItem {
    /// Whether the item is an album or an album's subfolder, whose files
    /// the summary reads for their formats and gains.
    fn is_album_like(&self) -> bool {
        matches!(self, Self::Row { key } if key.starts_with("album|") || key.starts_with("section|"))
    }
}

/// The answer to a request.
#[derive(Debug, Serialize)]
#[serde(tag = "kind", rename_all = "camelCase")]
pub(crate) enum PropertiesResponse {
    /// A request for one track.
    Track(Box<TrackProperties>),
    /// Any other request.
    Set(Box<SetProperties>),
    /// The library could not be read for a set.
    Error { error: String },
}

/// A request that its caller no longer waits for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) struct Cancelled;

/// Why a file could not be read, for the dialog to say in its words, and
/// the system's or the reader's own words.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct ReadFailure {
    /// `missing`, `permission`, `folder` or `unreadable`.
    reason: &'static str,
    detail: String,
}

impl ReadFailure {
    fn of_io(error: &std::io::Error) -> Self {
        let reason = match error.kind() {
            ErrorKind::NotFound => "missing",
            ErrorKind::PermissionDenied => "permission",
            _ => "unreadable",
        };
        Self {
            reason,
            detail: error.to_string(),
        }
    }

    fn unreadable(detail: impl Into<String>) -> Self {
        Self {
            reason: "unreadable",
            detail: detail.into(),
        }
    }
}

/// A track's tags, as the file has them.
#[derive(Debug, Clone, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct TrackTags {
    title: String,
    artist: String,
    album: String,
    album_artist: String,
    genre: String,
    composer: String,
    comment: String,
    year: Option<i32>,
    track_number: Option<u32>,
    track_total: Option<u32>,
    disc_number: Option<u32>,
    disc_total: Option<u32>,
}

/// A file's gain tags, as `ReplayGain` 2 has them: gains in dB to -18 LUFS,
/// and peaks as the highest sample's amplitude, 1.0 being full scale.
#[derive(Debug, Clone, Copy, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct ReplayGainValues {
    track_gain: Option<f64>,
    track_peak: Option<f64>,
    album_gain: Option<f64>,
    album_peak: Option<f64>,
}

/// The details of one track's file.
#[derive(Debug, Clone, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct TrackProperties {
    path: String,
    file_name: String,
    folder: String,
    /// Why the file could not be read; the details below are then only what
    /// could be found without reading it.
    failure: Option<ReadFailure>,
    size_bytes: Option<u64>,
    /// When the file was last modified, in seconds since the Unix epoch.
    modified_secs: Option<i64>,
    format: String,
    duration_secs: Option<f64>,
    sample_rate_hz: Option<u32>,
    bit_depth: Option<u8>,
    channels: Option<u8>,
    bitrate_kbps: Option<u32>,
    tags: TrackTags,
    replay_gain: ReplayGainValues,
    /// The pictures in the file's tags.
    embedded_pictures: usize,
    /// Whether the library has the track; `None` when the library could not
    /// be read, which `library_error` tells.
    in_library: Option<bool>,
    /// The library folder the track is in, when the library has it.
    library_folder: Option<String>,
    library_error: Option<String>,
}

/// The tracks of a set with one format, sample rate and bit depth.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct FormatCount {
    format: String,
    sample_rate_hz: Option<u32>,
    bit_depth: Option<u8>,
    tracks: usize,
}

/// A file of a set that could not be read.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct UnreadableFile {
    path: String,
    #[serde(flatten)]
    failure: ReadFailure,
}

/// A library folder of a set, and when it was last scanned.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct RootScan {
    path: String,
    name: String,
    /// When a scan of the whole folder last finished, in seconds since the
    /// Unix epoch; `None` when none is known to have.
    last_scanned_at: Option<i64>,
}

/// A summary of a set of tracks.
#[derive(Debug, Clone, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct SetProperties {
    track_count: usize,
    /// The artists and albums of the set's library tracks, as the library's
    /// tree has them: by their folders.
    artist_count: usize,
    album_count: usize,
    /// The total of the lengths known; `tracks_without_duration` have none.
    duration_secs: f64,
    tracks_without_duration: usize,
    size_bytes: u64,
    /// The tracks of the set that the library does not have.
    outside_library: usize,
    /// The folders of the set's items, the first [`LISTED_LIMIT`] of
    /// `folder_count`.
    folders: Vec<String>,
    folder_count: usize,
    first_year: Option<i32>,
    last_year: Option<i32>,
    /// For a set of albums or album subfolders: the formats of their files,
    /// the most common first.
    formats: Option<Vec<FormatCount>>,
    /// For a set of albums or album subfolders: how many of their files
    /// have an album gain.
    tracks_with_album_gain: Option<usize>,
    /// The files that could not be read, the first [`LISTED_LIMIT`] of
    /// `unreadable_count`.
    unreadable: Vec<UnreadableFile>,
    unreadable_count: usize,
    /// For a set with library folders or the whole library: those folders.
    roots: Vec<RootScan>,
}

/// Parses a request the dialog sends.
///
/// # Errors
///
/// Fails if `blob` is not a request.
pub(crate) fn parse_request(blob: &[u8]) -> Result<PropertiesRequest, String> {
    serde_json::from_slice(blob).map_err(|error| format!("invalid properties request: {error}"))
}

/// Serializes `response` for the dialog.
///
/// # Errors
///
/// Fails if the response cannot be written as JSON, which it always can.
pub(crate) fn serialize_response(response: &PropertiesResponse) -> Result<Vec<u8>, String> {
    serde_json::to_vec(response).map_err(|error| format!("could not write properties: {error}"))
}

/// Answers `request`, reading the library from the database `open_library`
/// opens. A request for one track answers with the track's details, even
/// when the library cannot be read; any other with a summary.
///
/// # Errors
///
/// Returns [`Cancelled`] once `cancelled` says the caller no longer waits.
pub(crate) fn load(
    request: &PropertiesRequest,
    open_library: impl FnOnce() -> Result<Connection, String>,
    cancelled: &dyn Fn() -> bool,
) -> Result<PropertiesResponse, Cancelled> {
    if cancelled() {
        return Err(Cancelled);
    }
    if let [PropertiesItem::Track { path }] = request.items.as_slice() {
        let library = open_library();
        let conn = library.as_ref().ok();
        let mut track = load_track(Path::new(path), conn, cancelled)?;
        if let Err(error) = library {
            track.library_error = Some(error);
        }
        return Ok(PropertiesResponse::Track(Box::new(track)));
    }
    let conn = match open_library() {
        Ok(conn) => conn,
        Err(error) => return Ok(PropertiesResponse::Error { error }),
    };
    match load_set(&request.items, &conn, cancelled) {
        Ok(set) => Ok(PropertiesResponse::Set(Box::new(set))),
        Err(SetError::Cancelled) => Err(Cancelled),
        Err(SetError::Library(error)) => Ok(PropertiesResponse::Error {
            error: format!("could not read the library: {error}"),
        }),
    }
}

/// The details of the file at `path`; the library's database `conn`, when
/// it could be opened, tells whether the library has it.
///
/// # Errors
///
/// Returns [`Cancelled`] once `cancelled` says the caller no longer waits,
/// between the stages of reading the file.
pub(crate) fn load_track(
    path: &Path,
    conn: Option<&Connection>,
    cancelled: &dyn Fn() -> bool,
) -> Result<TrackProperties, Cancelled> {
    let mut track = TrackProperties {
        path: path.to_string_lossy().into_owned(),
        file_name: path
            .file_name()
            .map(|name| name.to_string_lossy().into_owned())
            .unwrap_or_default(),
        folder: path
            .parent()
            .map(|folder| folder.to_string_lossy().into_owned())
            .unwrap_or_default(),
        ..TrackProperties::default()
    };
    let indexed = conn.map(|conn| library_summary_of(conn, path, cancelled));
    match indexed {
        Some(Ok(summary)) => {
            track.in_library = Some(summary.is_some());
            if let Some(summary) = &summary {
                track.library_folder = Some(summary.root_path.to_string_lossy().into_owned());
                track.duration_secs = summary.duration_secs;
            }
        }
        Some(Err(SetError::Cancelled)) => return Err(Cancelled),
        Some(Err(SetError::Library(error))) => {
            track.library_error = Some(format!("could not read the library: {error}"));
        }
        None => {}
    }
    match fs::metadata(path) {
        Ok(metadata) if metadata.is_dir() => {
            track.failure = Some(ReadFailure {
                reason: "folder",
                detail: String::new(),
            });
            return Ok(track);
        }
        Ok(metadata) => {
            track.size_bytes = Some(metadata.len());
            track.modified_secs = metadata.modified().ok().and_then(|time| {
                time.duration_since(UNIX_EPOCH)
                    .ok()
                    .and_then(|since| i64::try_from(since.as_secs()).ok())
            });
        }
        Err(error) => {
            track.failure = Some(ReadFailure::of_io(&error));
            return Ok(track);
        }
    }
    if cancelled() {
        return Err(Cancelled);
    }
    if is_raw_surround_file(path) {
        read_raw_surround(path, &mut track, cancelled)?;
    } else {
        match crate::panic_guard::read_tags(path) {
            // The metadata reads the file's tags again.
            Ok(_) if cancelled() => return Err(Cancelled),
            Ok(tagged) => read_tagged(path, &tagged, &mut track, cancelled)?,
            Err(error) => {
                track.format = crate::metadata::format_label_for_extension(path);
                track.failure = Some(ReadFailure::unreadable(error.to_string()));
            }
        }
    }
    Ok(track)
}

/// Reads a file that lofty reads: its properties and tags, and what the
/// stream itself tells of what they leave out.
fn read_tagged(
    path: &Path,
    tagged: &TaggedFile,
    track: &mut TrackProperties,
    cancelled: &dyn Fn() -> bool,
) -> Result<(), Cancelled> {
    let mut metadata = crate::metadata::load_metadata_for_path(path);
    // Probing the stream for what the tags leave out can read the whole
    // file.
    if cancelled() {
        return Err(Cancelled);
    }
    crate::metadata::apply_technical_details_at_once(path, &mut metadata);
    let properties = tagged.properties();
    let duration = properties.duration().as_secs_f64();
    if duration > 0.0 {
        track.duration_secs = Some(duration);
    }
    track.format = if metadata.format_label.is_empty() {
        crate::metadata::format_label_for(tagged.file_type(), path)
    } else {
        metadata.format_label.clone()
    };
    track.sample_rate_hz = metadata.sample_rate_hz;
    track.bit_depth = metadata.bit_depth;
    track.channels = metadata.channels;
    track.bitrate_kbps = metadata.bitrate_kbps;
    track.tags = tags_of(&metadata, Some(tagged));
    track.replay_gain = replay_gain_of(path, tagged);
    track.embedded_pictures = tagged.tags().iter().map(|tag| tag.pictures().len()).sum();
    Ok(())
}

/// Reads a raw AC3 or DTS file, which lofty does not read: its stream
/// through `GStreamer`, and its appended APE tags.
fn read_raw_surround(
    path: &Path,
    track: &mut TrackProperties,
    cancelled: &dyn Fn() -> bool,
) -> Result<(), Cancelled> {
    let metadata = crate::metadata::load_metadata_for_path(path);
    track.tags = tags_of(&metadata, None);
    track.format = metadata.format_label;
    // The probe runs `GStreamer` over the stream.
    if cancelled() {
        return Err(Cancelled);
    }
    let details = match raw_stream_details(path) {
        Ok(details) => details,
        Err(failure) => {
            track.failure = Some(failure);
            return Ok(());
        }
    };
    if !details.format_label.is_empty() {
        track.format = details.format_label;
    }
    track.duration_secs = details
        .duration_secs
        .map(f64::from)
        .filter(|seconds| *seconds > 0.0)
        .or(track.duration_secs);
    track.sample_rate_hz = details.sample_rate_hz;
    track.bit_depth = details.bit_depth;
    track.channels = details.channels;
    track.bitrate_kbps = details.bitrate_kbps;
    Ok(())
}

/// The stream of a raw AC3 or DTS file, as `GStreamer` reads it. The probe
/// names the format from the file's extension alone when it cannot read the
/// stream, so a file whose stream gives neither a sample rate nor, from its
/// frames, a length is one that could not be read.
fn raw_stream_details(
    path: &Path,
) -> Result<crate::raw_audio::RawAudioTechnicalDetails, ReadFailure> {
    probe_raw_surround_technical_details(path)
        .filter(|details| details.sample_rate_hz.is_some() || details.duration_secs.is_some())
        .ok_or_else(|| ReadFailure::unreadable("the stream could not be read"))
}

/// The tags of a track: those the player reads, as `metadata` has them,
/// and the others from the first tag of `tagged`, the file as lofty reads
/// it.
fn tags_of(metadata: &crate::metadata::TrackMetadata, tagged: Option<&TaggedFile>) -> TrackTags {
    let mut tags = TrackTags {
        title: metadata.title.clone(),
        artist: metadata.artist.clone(),
        album: metadata.album.clone(),
        album_artist: metadata.album_artist.clone(),
        genre: metadata.genre.clone(),
        year: metadata.year,
        track_number: metadata.track_number,
        track_total: metadata.track_total,
        ..TrackTags::default()
    };
    if let Some(tag) = tagged.and_then(|tagged| tagged.primary_tag().or_else(|| tagged.first_tag()))
    {
        tag.get_string(ItemKey::Composer)
            .unwrap_or_default()
            .clone_into(&mut tags.composer);
        tags.comment = tag
            .comment()
            .map(std::borrow::Cow::into_owned)
            .unwrap_or_default();
        tags.disc_number = tag.disk().filter(|number| *number > 0);
        tags.disc_total = tag.disk_total().filter(|total| *total > 0);
    }
    tags
}

/// A gain or peak tag's value: a number, maybe followed by its unit.
fn gain_value(text: &str) -> Option<f64> {
    let text = text.trim();
    let number = text
        .strip_suffix("dB")
        .or_else(|| text.strip_suffix("db"))
        .or_else(|| text.strip_suffix("DB"))
        .unwrap_or(text)
        .trim();
    number.parse::<f64>().ok().filter(|value| value.is_finite())
}

/// The gain tags of `tagged`, the file at `path`. An Opus file's R128 gains
/// take the place of any `ReplayGain` tags it has, as the Opus format
/// defines them and as playback reads them.
fn replay_gain_of(path: &Path, tagged: &TaggedFile) -> ReplayGainValues {
    let find = |key: ItemKey| {
        tagged
            .tags()
            .iter()
            .find_map(|tag| tag.get_string(key).and_then(gain_value))
    };
    let mut values = ReplayGainValues {
        track_gain: find(ItemKey::ReplayGainTrackGain),
        track_peak: find(ItemKey::ReplayGainTrackPeak),
        album_gain: find(ItemKey::ReplayGainAlbumGain),
        album_peak: find(ItemKey::ReplayGainAlbumPeak),
    };
    if tagged.file_type() == FileType::Opus {
        let (track, album) = opus_r128_gains(path);
        values.track_gain = track.or(values.track_gain);
        values.album_gain = album.or(values.album_gain);
    }
    values
}

/// The R128 track and album gains of the Opus file at `path`, as
/// `ReplayGain` gains. lofty's generic tag leaves these comments out, so the
/// file's own comments are read.
fn opus_r128_gains(path: &Path) -> (Option<f64>, Option<f64>) {
    let read = || {
        let mut file = fs::File::open(path)?;
        lofty::ogg::OpusFile::read_from(&mut file, lofty::config::ParseOptions::new())
    };
    let Ok(opus) = crate::panic_guard::guard_tag_read(path, read) else {
        return (None, None);
    };
    let comments = opus.vorbis_comments();
    let gain = |key: &str| {
        comments
            .get(key)
            .and_then(parse_r128_comment)
            .map(r128_to_replay_gain_db)
    };
    (gain("R128_TRACK_GAIN"), gain("R128_ALBUM_GAIN"))
}

/// The library's row of the file at `path`: the row of `path` itself, or
/// else the row of the track the library holds the file as through links;
/// see [`linked_summary`].
fn library_summary_of(
    conn: &Connection,
    path: &Path,
    cancelled: &dyn Fn() -> bool,
) -> Result<Option<TrackSummary>, SetError> {
    if let Some(summary) = crate::library::load_track_summary(conn, path)? {
        return Ok(Some(summary));
    }
    linked_summary(path, cancelled, |name| {
        // The library keeps paths as text, so it holds no file whose name
        // is not.
        name.to_str().map_or_else(
            || Ok(Vec::new()),
            |name| Ok(crate::library::load_track_summaries_named(conn, name)?),
        )
    })
}

/// The row of the track the library holds the file at `path` as under
/// another spelling of its path, among the rows `named` gives for the
/// file's name; see [`ResolvedFile`]. A scan keeps a file it reached
/// through a link inside a library folder at the link's path, while the
/// queue has a file opened from elsewhere by its canonical path.
fn linked_summary<I>(
    path: &Path,
    cancelled: &dyn Fn() -> bool,
    named: impl FnOnce(&OsStr) -> Result<I, SetError>,
) -> Result<Option<I::Item>, SetError>
where
    I: IntoIterator,
    I::Item: Borrow<TrackSummary>,
{
    // Resolving the paths reads the file system.
    if cancelled() {
        return Err(SetError::Cancelled);
    }
    let Some(file) = ResolvedFile::of(path) else {
        return Ok(None);
    };
    let found = file.find(
        named(file.name())?,
        |summary| &summary.borrow().path,
        cancelled,
    );
    if cancelled() {
        return Err(SetError::Cancelled);
    }
    Ok(found)
}

/// Takes into `gathered` the tracks of `unmatched`, which the library has
/// no rows of by their paths: the rows of `by_name` the library holds them
/// as through links, or else each as outside the library.
fn take_linked(
    gathered: &mut Gathered,
    roots: &[LibraryRoot],
    unmatched: Vec<PathBuf>,
    by_name: &HashMap<OsString, Vec<TrackSummary>>,
    cancelled: &dyn Fn() -> bool,
) -> Result<(), SetError> {
    for path in unmatched {
        if gathered.seen.contains(&path) {
            continue;
        }
        let named = |name: &OsStr| Ok(by_name.get(name).into_iter().flatten());
        match linked_summary(&path, cancelled, named)? {
            Some(summary) => {
                let (_, keys) = keys_of(roots, summary);
                gathered.take(summary.clone(), &keys);
            }
            None => {
                if gathered.seen.insert(path.clone()) {
                    gathered.outside.push(path);
                }
            }
        }
    }
    Ok(())
}

/// Every row of the library, by the name of its file.
fn summaries_by_name(
    conn: &Connection,
    cancelled: &dyn Fn() -> bool,
) -> Result<HashMap<OsString, Vec<TrackSummary>>, SetError> {
    if cancelled() {
        return Err(SetError::Cancelled);
    }
    let mut by_name = HashMap::<OsString, Vec<TrackSummary>>::new();
    for (index, summary) in crate::library::load_track_summaries(conn)?
        .into_iter()
        .enumerate()
    {
        if index % CANCEL_CHECK_INTERVAL == 0 && cancelled() {
            return Err(SetError::Cancelled);
        }
        if let Some(name) = summary.path.file_name() {
            by_name
                .entry(name.to_os_string())
                .or_default()
                .push(summary);
        }
    }
    Ok(by_name)
}

/// Why a summary, or the library's row of a track, could not be read.
#[derive(Debug)]
enum SetError {
    Cancelled,
    Library(rusqlite::Error),
}

impl From<rusqlite::Error> for SetError {
    fn from(error: rusqlite::Error) -> Self {
        Self::Library(error)
    }
}

/// The root of `roots` that holds `track`, as the library's tree picks it.
fn root_of<'a>(roots: &'a [LibraryRoot], track: &LibraryTrack) -> Option<&'a LibraryRoot> {
    roots
        .iter()
        .find(|root| !track.root_path.as_os_str().is_empty() && root.path == track.root_path)
        .or_else(|| {
            roots
                .iter()
                .filter(|root| track.path.starts_with(&root.path))
                .max_by_key(|root| root.path.components().count())
        })
}

/// The folder of the tree row at `depth` above `track` (0 its library
/// folder's, 1 its artist's, 2 its album's, 3 its album subfolder's): the
/// library folder and the first `depth` folders under it. A track directly
/// in its library folder has its artist there.
fn ancestor_folder(root: &LibraryRoot, track: &Path, depth: usize) -> PathBuf {
    let folders = track
        .strip_prefix(&root.path)
        .map(|rel| {
            rel.components()
                .filter_map(|component| match component {
                    Component::Normal(name) => Some(name.to_owned()),
                    _ => None,
                })
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();
    let shown = depth.min(folders.len().saturating_sub(1));
    folders[..shown]
        .iter()
        .fold(root.path.clone(), |folder, name| folder.join(name))
}

/// The tracks the set takes, each once, and what it gathers from the
/// library on the way.
#[derive(Default)]
struct Gathered {
    tracks: Vec<TrackSummary>,
    seen: HashSet<PathBuf>,
    folders: BTreeSet<PathBuf>,
    artists: HashSet<String>,
    albums: HashSet<String>,
    outside: Vec<PathBuf>,
}

impl Gathered {
    /// Takes a library track, with the tree's keys of the rows above it.
    fn take(&mut self, track: TrackSummary, keys: &[String]) {
        if !self.seen.insert(track.path.clone()) {
            return;
        }
        if let Some(artist) = keys.get(1) {
            self.artists.insert(artist.clone());
        }
        if let Some(album) = keys.get(2) {
            self.albums.insert(album.clone());
        }
        self.tracks.push(track);
    }
}

/// The tree's keys of the rows above `summary`, outermost first.
fn keys_of(roots: &[LibraryRoot], summary: &TrackSummary) -> (LibraryTrack, Vec<String>) {
    let track = LibraryTrack {
        path: summary.path.clone(),
        root_path: summary.root_path.clone(),
        artist: summary.artist.clone(),
        ..LibraryTrack::default()
    };
    let keys = track_ancestor_keys(roots, &track);
    (track, keys)
}

fn load_set(
    items: &[PropertiesItem],
    conn: &Connection,
    cancelled: &dyn Fn() -> bool,
) -> Result<SetProperties, SetError> {
    if cancelled() {
        return Err(SetError::Cancelled);
    }
    // One read transaction, so the roots and tracks are of one moment
    // while a scan writes.
    let tx = conn.unchecked_transaction()?;
    let roots_with_times = crate::library::load_roots_with_scan_times(&tx)?;
    let roots: Vec<LibraryRoot> = roots_with_times
        .iter()
        .map(|(root, _)| root.clone())
        .collect();
    let whole_library = items.contains(&PropertiesItem::Library);
    let row_keys: HashSet<&str> = items
        .iter()
        .filter_map(|item| match item {
            PropertiesItem::Row { key } => Some(key.as_str()),
            _ => None,
        })
        .collect();

    let mut gathered = Gathered::default();
    if whole_library || !row_keys.is_empty() {
        for (index, summary) in crate::library::load_track_summaries(&tx)?
            .into_iter()
            .enumerate()
        {
            if index % CANCEL_CHECK_INTERVAL == 0 && cancelled() {
                return Err(SetError::Cancelled);
            }
            let (track, keys) = keys_of(&roots, &summary);
            let mut taken = whole_library;
            if let Some(root) = root_of(&roots, &track) {
                for (depth, key) in keys.iter().enumerate() {
                    if row_keys.contains(key.as_str()) {
                        taken = true;
                        gathered
                            .folders
                            .insert(ancestor_folder(root, &track.path, depth));
                    }
                }
            }
            if taken {
                gathered.take(summary, &keys);
            }
        }
    }
    // The tracks not found by their paths, which the library may hold
    // through links.
    let mut unmatched = Vec::new();
    for (index, item) in items.iter().enumerate() {
        if index % CANCEL_CHECK_INTERVAL == 0 && cancelled() {
            return Err(SetError::Cancelled);
        }
        let PropertiesItem::Track { path } = item else {
            continue;
        };
        let path = PathBuf::from(path);
        if gathered.seen.contains(&path) {
            continue;
        }
        match crate::library::load_track_summary(&tx, &path)? {
            Some(summary) => {
                let (_, keys) = keys_of(&roots, &summary);
                gathered.take(summary, &keys);
            }
            None => unmatched.push(path),
        }
    }
    let by_name = if unmatched.is_empty() {
        HashMap::new()
    } else {
        summaries_by_name(&tx, cancelled)?
    };
    // The links are resolved after the transaction ends, as the files are
    // read, so a slow file system does not hold up a scan's writes.
    drop(tx);
    take_linked(&mut gathered, &roots, unmatched, &by_name, cancelled)?;

    let mut set = summarize(&gathered, cancelled)?;
    if whole_library {
        set.folder_count = roots.len();
        set.folders = roots
            .iter()
            .take(LISTED_LIMIT)
            .map(|root| root.path.to_string_lossy().into_owned())
            .collect();
    }
    set.roots = roots_with_times
        .into_iter()
        .filter(|(root, _)| {
            whole_library || row_keys.contains(root_row_key(&root.path.to_string_lossy()).as_str())
        })
        .map(|(root, last_scanned_at)| RootScan {
            path: root.path.to_string_lossy().into_owned(),
            name: root.name,
            last_scanned_at,
        })
        .collect();
    if !items.is_empty() && items.iter().all(PropertiesItem::is_album_like) {
        probe_formats(&gathered.tracks, &mut set, cancelled)?;
    }
    Ok(set)
}

/// The totals of what `gathered` took: of library tracks from the library,
/// of the others from their files.
fn summarize(gathered: &Gathered, cancelled: &dyn Fn() -> bool) -> Result<SetProperties, SetError> {
    let mut set = SetProperties {
        track_count: gathered.tracks.len() + gathered.outside.len(),
        artist_count: gathered.artists.len(),
        album_count: gathered.albums.len(),
        outside_library: gathered.outside.len(),
        folder_count: gathered.folders.len(),
        folders: gathered
            .folders
            .iter()
            .take(LISTED_LIMIT)
            .map(|folder| folder.to_string_lossy().into_owned())
            .collect(),
        ..SetProperties::default()
    };
    for track in &gathered.tracks {
        set.size_bytes = set.size_bytes.saturating_add(track.size_bytes);
        match track.duration_secs {
            Some(seconds) => set.duration_secs += seconds,
            None => set.tracks_without_duration += 1,
        }
        if let Some(year) = track.year.filter(|year| *year > 0) {
            set.first_year = Some(set.first_year.map_or(year, |first| first.min(year)));
            set.last_year = Some(set.last_year.map_or(year, |last| last.max(year)));
        }
    }
    for path in &gathered.outside {
        if cancelled() {
            return Err(SetError::Cancelled);
        }
        match outside_track_totals(path) {
            Ok((size, duration)) => {
                set.size_bytes = set.size_bytes.saturating_add(size);
                match duration {
                    Ok(Some(seconds)) => set.duration_secs += seconds,
                    Ok(None) => set.tracks_without_duration += 1,
                    Err(failure) => {
                        set.tracks_without_duration += 1;
                        note_unreadable(&mut set, path, failure);
                    }
                }
            }
            Err(failure) => {
                set.tracks_without_duration += 1;
                note_unreadable(&mut set, path, failure);
            }
        }
    }
    Ok(set)
}

/// The size of a file the library does not have, and its length, if its
/// stream tells it, or why its stream could not be read.
type OutsideTotals = (u64, Result<Option<f64>, ReadFailure>);

fn outside_track_totals(path: &Path) -> Result<OutsideTotals, ReadFailure> {
    let size = fs::metadata(path)
        .map_err(|error| ReadFailure::of_io(&error))?
        .len();
    let duration = if is_raw_surround_file(path) {
        raw_stream_details(path).map(|details| details.duration_secs.map(f64::from))
    } else {
        crate::panic_guard::read_tags(path)
            .map(|tagged| Some(tagged.properties().duration().as_secs_f64()))
            .map_err(|error| ReadFailure::unreadable(error.to_string()))
    };
    Ok((
        size,
        duration.map(|seconds| seconds.filter(|seconds| *seconds > 0.0)),
    ))
}

fn note_unreadable(set: &mut SetProperties, path: &Path, failure: ReadFailure) {
    set.unreadable_count += 1;
    if set.unreadable.len() < LISTED_LIMIT {
        set.unreadable.push(UnreadableFile {
            path: path.to_string_lossy().into_owned(),
            failure,
        });
    }
}

/// What a set of albums tells of each file: its format, sample rate and bit
/// depth, and whether it has an album gain.
struct BriefDetails {
    format: String,
    sample_rate_hz: Option<u32>,
    bit_depth: Option<u8>,
    album_gain: bool,
}

fn brief_details(path: &Path) -> Result<BriefDetails, ReadFailure> {
    fs::metadata(path).map_err(|error| ReadFailure::of_io(&error))?;
    if is_raw_surround_file(path) {
        let details = raw_stream_details(path)?;
        // The player reads no gain from a raw stream's tags.
        return Ok(BriefDetails {
            format: details.format_label,
            sample_rate_hz: details.sample_rate_hz,
            bit_depth: details.bit_depth,
            album_gain: false,
        });
    }
    let tagged = crate::panic_guard::read_tags(path)
        .map_err(|error| ReadFailure::unreadable(error.to_string()))?;
    let properties = tagged.properties();
    let mut details = BriefDetails {
        format: crate::metadata::format_label_for(tagged.file_type(), path),
        sample_rate_hz: properties.sample_rate(),
        bit_depth: properties.bit_depth(),
        album_gain: replay_gain_of(path, &tagged).album_gain.is_some(),
    };
    // A format lofty reads without its sample rate, such as some MP4
    // streams: the stream tells.
    if details.sample_rate_hz.is_none() {
        let mut metadata = crate::metadata::load_metadata_for_path(path);
        crate::metadata::apply_technical_details_at_once(path, &mut metadata);
        details.sample_rate_hz = metadata.sample_rate_hz;
        details.bit_depth = details.bit_depth.or(metadata.bit_depth);
        if !metadata.format_label.is_empty() {
            details.format = metadata.format_label;
        }
    }
    Ok(details)
}

/// Reads each of `tracks` for the formats a set of albums mixes, and for
/// how many of its files have an album gain.
fn probe_formats(
    tracks: &[TrackSummary],
    set: &mut SetProperties,
    cancelled: &dyn Fn() -> bool,
) -> Result<(), SetError> {
    let mut formats = BTreeMap::<(String, Option<u32>, Option<u8>), usize>::new();
    let mut with_album_gain = 0;
    let mut paths: Vec<&Path> = tracks.iter().map(|track| track.path.as_path()).collect();
    paths.sort_unstable();
    for path in paths {
        if cancelled() {
            return Err(SetError::Cancelled);
        }
        match brief_details(path) {
            Ok(details) => {
                *formats
                    .entry((details.format, details.sample_rate_hz, details.bit_depth))
                    .or_default() += 1;
                with_album_gain += usize::from(details.album_gain);
            }
            Err(failure) => note_unreadable(set, path, failure),
        }
    }
    let mut counts: Vec<FormatCount> = formats
        .into_iter()
        .map(
            |((format, sample_rate_hz, bit_depth), tracks)| FormatCount {
                format,
                sample_rate_hz,
                bit_depth,
                tracks,
            },
        )
        .collect();
    // The most common first; formats as common in the order of their keys.
    counts.sort_by(|a, b| b.tracks.cmp(&a.tracks));
    set.formats = Some(counts);
    set.tracks_with_album_gain = Some(with_album_gain);
    Ok(())
}

#[cfg(test)]
mod tests;
