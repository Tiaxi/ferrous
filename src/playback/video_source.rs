// SPDX-License-Identifier: GPL-3.0-or-later

//! Expose only the chosen compressed stream to playbin3. With multiple
//! inputs, uridecodebin3 can forward the audio EOS before the longer
//! video and other soundtracks have drained, losing a gapless handover.

use gstreamer::{self as gst, glib, prelude::*};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

glib::wrapper! {
    pub(crate) struct VideoSource(ObjectSubclass<imp::VideoSource>)
        @extends gst::Bin, gst::Element, gst::Object,
        @implements gst::URIHandler, gst::ChildProxy;
}

pub(super) fn uri(file: &str, number: u32) -> String {
    static REGISTERED: OnceLock<Result<(), glib::BoolError>> = OnceLock::new();
    REGISTERED.get_or_init(|| {
        gst::Element::register(
            None,
            "ferrousvideosrc",
            gst::Rank::PRIMARY,
            VideoSource::static_type(),
        )
    });
    format!("ferrous-video://{number}/{file}")
}

fn split_uri(uri: &str) -> Option<(u32, &str)> {
    let (number, file) = uri.strip_prefix("ferrous-video://")?.split_once('/')?;
    Some((number.parse().ok()?, file))
}

/// Both the wrapper and its file source can report the same input.
pub(super) fn file_path(uri: &str) -> Option<PathBuf> {
    let file = split_uri(uri).map_or(uri, |(_, file)| file);
    url::Url::parse(file).ok()?.to_file_path().ok()
}

/// On failure, check the existing demuxer without opening the file again.
/// Only the chosen audio pad is linked to the source's output.
pub(super) fn has_alternative(playbin: &gst::Element, path: &Path) -> bool {
    let Some(bin) = playbin.downcast_ref::<gst::Bin>() else {
        return false;
    };
    bin.iterate_recurse()
        .into_iter()
        .flatten()
        .filter_map(|element| element.downcast::<VideoSource>().ok())
        .filter(|source| source.uri().and_then(|uri| file_path(&uri)).as_deref() == Some(path))
        .flat_map(|source| source.children())
        .flat_map(|child| child.src_pads())
        .any(|pad| {
            pad.name().starts_with("audio_")
                && !pad.is_linked()
                && pad
                    .current_caps()
                    .is_some_and(|caps| crate::video::can_decode(&caps))
        })
}

mod imp {
    use super::{glib, gst, OnceLock};
    use gst::prelude::*;
    use gst::subclass::prelude::*;
    use std::sync::LazyLock;

    #[derive(Default)]
    pub(crate) struct VideoSource {
        uri: OnceLock<String>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for VideoSource {
        const NAME: &'static str = "FerrousVideoSource";
        type Type = super::VideoSource;
        type ParentType = gst::Bin;
        type Interfaces = (gst::URIHandler,);
    }
    impl ObjectImpl for VideoSource {}
    impl GstObjectImpl for VideoSource {}
    impl BinImpl for VideoSource {}
    impl ElementImpl for VideoSource {
        fn metadata() -> Option<&'static gst::subclass::ElementMetadata> {
            static INFO: LazyLock<gst::subclass::ElementMetadata> = LazyLock::new(|| {
                gst::subclass::ElementMetadata::new(
                    "Video soundtrack",
                    "Source/File",
                    "Read one audio track of a video",
                    "Ferrous",
                )
            });
            Some(&INFO)
        }
        fn pad_templates() -> &'static [gst::PadTemplate] {
            static TEMPLATES: LazyLock<Vec<gst::PadTemplate>> = LazyLock::new(|| {
                gst::PadTemplate::new(
                    "src",
                    gst::PadDirection::Src,
                    gst::PadPresence::Always,
                    &gst::Caps::new_any(),
                )
                .into_iter()
                .collect()
            });
            &TEMPLATES
        }
    }

    impl URIHandlerImpl for VideoSource {
        const URI_TYPE: gst::URIType = gst::URIType::Src;
        fn protocols() -> &'static [&'static str] {
            &["ferrous-video"]
        }
        fn uri(&self) -> Option<String> {
            self.uri.get().cloned()
        }
        fn set_uri(&self, uri: &str) -> Result<(), glib::Error> {
            self.configure(uri)
                .map_err(|e| glib::Error::new(gst::URIError::BadUri, &e.to_string()))
        }
    }
    impl VideoSource {
        fn configure(&self, uri: &str) -> anyhow::Result<()> {
            let (number, file) =
                super::split_uri(uri).ok_or_else(|| anyhow::anyhow!("Invalid soundtrack URI"))?;
            let (path, host) = glib::filename_from_uri(file)?;
            anyhow::ensure!(host.is_none(), "Only local videos are supported");
            let bin = self.obj();
            let source = glib::Object::builder::<crate::playback::file_source::FileSource>()
                .property("name", "video-file")
                .property("location", path.to_string_lossy().to_string())
                .build();
            crate::video::expose_audio(bin.upcast_ref(), source.upcast_ref(), &path, number)?;
            let _ = self.uri.set(uri.to_owned());
            Ok(())
        }
    }
}
