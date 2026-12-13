// SPDX-License-Identifier: GPL-3.0-or-later

//! Read-only view shared by the library, Now Playing and Properties. Edits
//! always reopen the native file with lofty and never save a discovered tag.

use std::path::Path;

use lofty::file::{AudioFile, FileType, TaggedFile, TaggedFileExt};
use lofty::properties::FileProperties;
use lofty::tag::Tag;

pub(crate) enum FileTags {
    Native(TaggedFile),
    #[cfg(feature = "gst")]
    Discovered(FileProperties, Tag),
}

impl FileTags {
    pub(crate) fn read(path: &Path) -> lofty::error::Result<Self> {
        crate::panic_guard::guard_tag_read(path, || Self::open(path))
    }

    pub(crate) fn read_catching_panic(path: &Path) -> Result<lofty::error::Result<Self>, String> {
        crate::panic_guard::catch_tag_read(path, || Self::open(path))
    }

    fn open(path: &Path) -> lofty::error::Result<Self> {
        #[cfg(feature = "gst")]
        if crate::video::is_video(path) {
            return Self::video(path, 0, &mut super::TrackMetadata::default()).map_err(Into::into);
        }
        #[cfg(feature = "gst")]
        if super::uses_discoverer(path) {
            return discover(path).map_err(Into::into);
        }
        crate::panic_guard::open_tags(path).map(Self::Native)
    }

    #[cfg(feature = "gst")]
    pub(super) fn video(
        path: &Path,
        number: u32,
        metadata: &mut super::TrackMetadata,
    ) -> std::io::Result<Self> {
        let streams = crate::video::inspect(path).map_err(std::io::Error::other)?;
        let stream = if number == 0 {
            streams.iter().find(|s| s.track.default)
        } else {
            streams.get(number as usize - 1)
        }
        .ok_or_else(|| std::io::Error::other("No audio track in this video."))?;
        metadata.video_duration = stream.duration;
        metadata.audio_tracks = streams.iter().map(|s| s.track.clone()).collect();
        let properties = FileProperties::new(
            stream.duration.unwrap_or_default(),
            None,
            stream.bitrate,
            stream.rate,
            None,
            Some(stream.track.channels).filter(|n| *n != 0),
            None,
        );
        Ok(Self::Discovered(properties, import_tags(&stream.tags)))
    }

    pub(crate) fn properties(&self) -> &FileProperties {
        match self {
            Self::Native(file) => file.properties(),
            #[cfg(feature = "gst")]
            Self::Discovered(properties, _) => properties,
        }
    }

    pub(crate) fn format(&self, path: &Path) -> String {
        match self {
            Self::Native(file) => super::format_label_for(file.file_type(), path),
            #[cfg(feature = "gst")]
            Self::Discovered(..) => super::format_label_for_extension(path),
        }
    }

    pub(crate) fn is_opus(&self) -> bool {
        matches!(self, Self::Native(file) if file.file_type() == FileType::Opus)
    }

    pub(crate) fn tags(&self) -> &[Tag] {
        match self {
            Self::Native(file) => file.tags(),
            #[cfg(feature = "gst")]
            Self::Discovered(_, tag) => std::slice::from_ref(tag),
        }
    }

    pub(crate) fn preferred(&self) -> Option<&Tag> {
        match self {
            Self::Native(file) => file.primary_tag().or_else(|| file.first_tag()),
            #[cfg(feature = "gst")]
            Self::Discovered(_, tag) => Some(tag),
        }
    }
}

#[cfg(feature = "gst")]
fn discover(path: &Path) -> std::io::Result<FileTags> {
    use gstreamer as gst;
    use gstreamer_pbutils::{prelude::*, Discoverer, DiscovererContainerInfo};
    use std::io::{Error, ErrorKind};

    gst::init().map_err(Error::other)?;
    crate::raw_audio::configure_raw_surround_decoding();
    let uri = url::Url::from_file_path(path).map_err(|()| Error::from(ErrorKind::InvalidInput))?;
    let reader = Discoverer::new(gst::ClockTime::from_seconds(10)).map_err(Error::other)?;
    let info = reader.discover_uri(uri.as_str()).map_err(Error::other)?;
    let audio = info
        .audio_streams()
        .into_iter()
        .next()
        .ok_or_else(|| Error::new(ErrorKind::InvalidData, "no audio stream"))?;
    let properties = FileProperties::new(
        std::time::Duration::from_nanos(info.duration().map_or(0, gst::ClockTime::nseconds)),
        None,
        Some(audio.bitrate() / 1000).filter(|v| *v > 0),
        Some(audio.sample_rate()).filter(|v| *v > 0),
        u8::try_from(audio.depth()).ok().filter(|v| *v > 0),
        u8::try_from(audio.channels()).ok().filter(|v| *v > 0),
        None,
    );
    // Matroska stream titles can be labels such as "Stereo". Prefer the
    // recording's title and use this stream to fill missing container tags.
    let mut tags = info
        .stream_info()
        .and_then(|stream| stream.downcast::<DiscovererContainerInfo>().ok())
        .and_then(|container| container.tags())
        .unwrap_or_default();
    if let Some(stream) = audio.tags() {
        tags.make_mut().insert(&stream, gst::TagMergeMode::Keep);
    }
    Ok(FileTags::Discovered(properties, import_tags(&tags)))
}

#[cfg(feature = "gst")]
fn import_tags(tags: &gstreamer::TagListRef) -> Tag {
    use gstreamer::tags as gst;
    use lofty::picture::Picture;
    use lofty::tag::{ItemKey, TagType};

    // Use the Vorbis key mapping for the in-memory fields. These formats
    // have no native tag type in lofty.
    let mut tag = Tag::new(TagType::VorbisComments);
    for (key, value) in [
        (ItemKey::TrackTitle, tags.get::<gst::Title>()),
        (ItemKey::TrackArtist, tags.get::<gst::Artist>()),
        (ItemKey::AlbumTitle, tags.get::<gst::Album>()),
        (ItemKey::AlbumArtist, tags.get::<gst::AlbumArtist>()),
        (ItemKey::Genre, tags.get::<gst::Genre>()),
        (ItemKey::Composer, tags.get::<gst::Composer>()),
        (ItemKey::Comment, tags.get::<gst::Comment>()),
    ] {
        if let Some(value) = value {
            tag.insert_text(key, value.get().to_owned());
        }
    }
    for (key, value) in [
        (ItemKey::TrackNumber, tags.get::<gst::TrackNumber>()),
        (ItemKey::TrackTotal, tags.get::<gst::TrackCount>()),
        (ItemKey::DiscNumber, tags.get::<gst::AlbumVolumeNumber>()),
        (ItemKey::DiscTotal, tags.get::<gst::AlbumVolumeCount>()),
    ] {
        if let Some(value) = value {
            tag.insert_text(key, value.get().to_string());
        }
    }
    let year = tags
        .get::<gst::DateTime>()
        .map(|v| v.get().year())
        .or_else(|| tags.get::<gst::Date>().map(|v| i32::from(v.get().year())));
    if let Some(year) = year {
        tag.insert_text(ItemKey::RecordingDate, year.to_string());
    }
    for (key, value) in [
        (ItemKey::ReplayGainTrackGain, tags.get::<gst::TrackGain>()),
        (ItemKey::ReplayGainTrackPeak, tags.get::<gst::TrackPeak>()),
        (ItemKey::ReplayGainAlbumGain, tags.get::<gst::AlbumGain>()),
        (ItemKey::ReplayGainAlbumPeak, tags.get::<gst::AlbumPeak>()),
    ] {
        if let Some(value) = value {
            tag.insert_text(key, value.get().to_string());
        }
    }
    if let Some(image) = tags
        .get::<gst::Image>()
        .or_else(|| tags.get::<gst::PreviewImage>())
    {
        if let Some(data) = image.get().buffer().and_then(|b| b.map_readable().ok()) {
            tag.push_picture(Picture::unchecked(data.as_slice().to_vec()).build());
        }
    }
    tag
}
