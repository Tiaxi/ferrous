// SPDX-License-Identifier: GPL-3.0-or-later

//! Audio choices in a local video. Zero requests the container default.
//! Explicit choices are one-based in demuxer stream-id order: pad arrival
//! and the order in which parsers finish are not stable across pipelines.

use std::path::Path;

pub(crate) fn is_video(path: &Path) -> bool {
    path.extension().is_some_and(|ext| {
        ["mkv", "webm", "mp4", "mov", "avi"]
            .iter()
            .any(|name| ext.eq_ignore_ascii_case(name))
    })
}

pub(crate) fn has_audio(path: &Path) -> Option<bool> {
    #[cfg(feature = "gst")]
    {
        inspect(path).ok().map(|tracks| !tracks.is_empty())
    }
    #[cfg(not(feature = "gst"))]
    {
        let _ = path;
        None
    }
}

#[derive(Clone, Debug, Default)]
pub(crate) struct Track {
    pub language: String,
    pub title: String,
    pub codec: String,
    pub channels: u8,
    pub default: bool,
    pub unavailable: bool,
}

#[cfg(feature = "gst")]
pub(crate) use backend::*;

#[cfg(feature = "gst")]
mod backend {
    use super::{Path, Track};
    use gst::tags;
    use gstreamer::{self as gst, prelude::*};
    use std::time::Duration;

    pub(crate) struct Stream {
        pub track: Track,
        pub tags: gst::TagList,
        pub rate: Option<u32>,
        pub bitrate: Option<u32>,
        pub duration: Option<Duration>,
    }

    fn preference(flags: gst::StreamFlags) -> u8 {
        if flags.contains(gst::StreamFlags::SELECT) {
            0
        } else if flags.contains(gst::StreamFlags::UNSELECT) {
            2
        } else {
            1
        }
    }

    fn selected_pad(demux: &gst::Element, number: u32) -> Option<gst::Pad> {
        let mut audio: Vec<_> = demux
            .src_pads()
            .into_iter()
            .filter(|p| p.name().starts_with("audio_"))
            .collect();
        audio.sort_by_key(gst::Pad::stream_id);
        if number == 0 {
            audio.into_iter().min_by_key(|p| {
                p.sticky_event::<gst::event::StreamStart>(0)
                    .map_or(1, |e| preference(e.stream_flags()))
            })
        } else {
            audio.into_iter().nth(number as usize - 1)
        }
    }

    /// Give playback and analysis one statically linked output before
    /// either goes to Paused. The upstream demuxer must not start pushing
    /// while the downstream decoder is still unlinked and inactive.
    pub(crate) fn expose_audio(
        bin: &gst::Bin,
        source: &gst::Element,
        path: &Path,
        number: u32,
    ) -> anyhow::Result<()> {
        let demux = demuxer(path)?;
        bin.add_many([source, &demux])?;
        source.link(&demux)?;
        let ghost = gst::GhostPad::builder(gst::PadDirection::Src)
            .name("src")
            .build();
        bin.add_pad(&ghost)?;
        let weak = ghost.downgrade();
        demux.connect_no_more_pads(move |demux| {
            let Some(ghost) = weak.upgrade() else { return };
            if let Some(pad) = selected_pad(demux, number) {
                if ghost.set_target(Some(&pad)).is_ok() {
                    return;
                }
            }
            gst::element_error!(
                demux,
                gst::StreamError::Demux,
                ("This video has no matching audio track.")
            );
        });
        demux.connect_pad_removed(move |_, pad| {
            if ghost.target().as_ref() == Some(pad) {
                let _ = ghost.set_target(gst::Pad::NONE);
            }
        });
        Ok(())
    }

    fn demuxer(path: &Path) -> anyhow::Result<gst::Element> {
        let ext = path.extension().unwrap_or_default();
        let factory = if ext.eq_ignore_ascii_case("avi") {
            "avidemux"
        } else if ext.eq_ignore_ascii_case("mkv") || ext.eq_ignore_ascii_case("webm") {
            "matroskademux"
        } else {
            "qtdemux"
        };
        Ok(gst::ElementFactory::make(factory).build()?)
    }

    fn tagged_length(tags: &gst::TagListRef) -> Option<Duration> {
        tags.iter_tag::<tags::ExtendedComment>().find_map(|value| {
            let mut time = value.get().strip_prefix("DURATION=")?.split(':');
            let hours = time.next()?.parse::<u32>().ok()?;
            let minutes = time.next()?.parse::<u32>().ok()?;
            let seconds = time.next()?.parse::<f64>().ok()?;
            Duration::try_from_secs_f64(
                f64::from(hours) * 3600.0 + f64::from(minutes) * 60.0 + seconds,
            )
            .ok()
        })
    }

    pub(crate) fn duration(pad: &gst::Pad) -> Option<Duration> {
        let tagged = (0..)
            .map_while(|i| pad.sticky_event::<gst::event::Tag>(i))
            .filter(|ev| ev.tag().scope() == gst::TagScope::Stream)
            .find_map(|ev| tagged_length(ev.tag()));
        // QuickTime edit lists carry each track's actual stop in the segment.
        let segment = pad.sticky_event::<gst::event::Segment>(0);
        let stop = segment
            .as_ref()
            .and_then(|event| event.segment().downcast_ref::<gst::ClockTime>())
            .and_then(|s| s.to_stream_time(s.stop()));
        tagged.or_else(|| {
            stop.or_else(|| {
                if pad.direction() == gst::PadDirection::Sink {
                    pad.peer_query_duration::<gst::ClockTime>()
                } else {
                    pad.query_duration::<gst::ClockTime>()
                }
            })
            .map(|t| Duration::from_nanos(t.nseconds()))
        })
    }

    pub(crate) fn can_decode(caps: &gst::CapsRef) -> bool {
        caps.structure(0).is_some_and(|s| s.name() == "audio/x-raw")
            || gst::ElementFactory::factories_with_type(
                gst::ElementFactoryType::DECODER | gst::ElementFactoryType::MEDIA_AUDIO,
                gst::Rank::MARGINAL,
            )
            .iter()
            .any(|factory| factory.can_sink_any_caps(caps))
    }

    fn describe(pad: &gst::Pad) -> Option<Stream> {
        let caps = pad.current_caps()?;
        let format = caps.structure(0)?;
        let mut tags = gst::TagList::new();
        let mut track = Track::default();
        for event in (0..).map_while(|i| pad.sticky_event::<gst::event::Tag>(i)) {
            let t = event.tag();
            let global = t.scope() == gst::TagScope::Global;
            if !global {
                if let Some(title) = t.get::<tags::Title>() {
                    title.get().clone_into(&mut track.title);
                }
            }
            tags.make_mut().insert(
                t,
                if global {
                    gst::TagMergeMode::Replace
                } else {
                    gst::TagMergeMode::Keep
                },
            );
        }
        track.language = tags
            .get::<tags::LanguageCode>()
            .map(|v| v.get().to_owned())
            .unwrap_or_default();
        track.channels = format
            .get::<i32>("channels")
            .ok()
            .and_then(|n| u8::try_from(n).ok())
            .unwrap_or_default();
        track.codec = match format.name().as_str() {
            "audio/x-raw" => "PCM".to_owned(),
            "audio/x-flac" => "FLAC".to_owned(),
            "audio/x-vorbis" => "Vorbis".to_owned(),
            "audio/x-opus" => "Opus".to_owned(),
            "audio/mpeg" if format.get::<i32>("mpegversion").ok() == Some(4) => "AAC".to_owned(),
            "audio/x-ac3" => "AC-3".to_owned(),
            "audio/x-eac3" => "E-AC-3".to_owned(),
            _ => gstreamer_pbutils::pb_utils_get_codec_description(&caps).to_string(),
        };
        track.unavailable = !can_decode(&caps);
        Some(Stream {
            track,
            rate: format
                .get::<i32>("rate")
                .ok()
                .and_then(|n| u32::try_from(n).ok()),
            bitrate: tags.get::<tags::Bitrate>().map(|b| b.get() / 1000),
            duration: duration(pad),
            tags,
        })
    }

    /// Demux only, on a worker. Stop at the first compressed packet of
    /// each audio pad, when its tags, caps and initial segment are sticky.
    /// No decoder (including a video decoder) is involved in discovery.
    pub(crate) fn inspect(path: &Path) -> anyhow::Result<Vec<Stream>> {
        gst::init()?;
        let pipeline = gst::Pipeline::new();
        let src = gst::ElementFactory::make("filesrc")
            .property("location", path)
            .build()?;
        let demux = demuxer(path)?;
        pipeline.add_many([&src, &demux])?;
        src.link(&demux)?;
        let (tx, rx) = crossbeam_channel::unbounded();
        let errors = tx.clone();
        let bus = pipeline
            .bus()
            .ok_or_else(|| anyhow::anyhow!("No pipeline bus"))?;
        bus.set_sync_handler(move |_, msg| {
            if let gst::MessageView::Error(err) = msg.view() {
                let _ = errors.send(Err(anyhow::anyhow!("{}", err.error())));
            }
            gst::BusSyncReply::Drop
        });
        let packets = tx.clone();
        demux.connect_pad_added(move |_, pad| {
            if !pad.name().starts_with("audio_") {
                return;
            }
            let ready = packets.clone();
            let first = std::sync::atomic::AtomicBool::new(true);
            pad.add_probe(
                gst::PadProbeType::BUFFER | gst::PadProbeType::EVENT_DOWNSTREAM,
                move |pad, info| {
                    let buffer = info.buffer().is_some();
                    if (buffer
                        || info
                            .event()
                            .is_some_and(|ev| ev.type_() == gst::EventType::Eos))
                        && first.swap(false, std::sync::atomic::Ordering::Relaxed)
                    {
                        let _ = ready.send(Ok(Some(pad.clone())));
                    }
                    if buffer {
                        gst::PadProbeReturn::Drop
                    } else {
                        gst::PadProbeReturn::Ok
                    }
                },
            );
        });
        demux.connect_no_more_pads(move |_| {
            let _ = tx.send(Ok(None));
        });
        let read = || -> anyhow::Result<_> {
            pipeline.set_state(gst::State::Playing)?;
            let deadline = std::time::Instant::now() + Duration::from_secs(10);
            let mut expected = None;
            let mut pads = Vec::new();
            while expected != Some(pads.len()) {
                match rx.recv_deadline(deadline)?? {
                    Some(pad) => pads.push(pad),
                    None => {
                        expected = Some(
                            demux
                                .src_pads()
                                .iter()
                                .filter(|p| p.name().starts_with("audio_"))
                                .count(),
                        );
                    }
                }
            }
            pads.sort_by_key(gst::Pad::stream_id);
            let default = selected_pad(&demux, 0);
            pads.iter()
                .map(|p| {
                    let mut stream =
                        describe(p).ok_or_else(|| anyhow::anyhow!("Missing audio format"))?;
                    stream.track.default = Some(p) == default.as_ref();
                    Ok(stream)
                })
                .collect::<anyhow::Result<Vec<_>>>()
        };
        let result = read();
        let _ = pipeline.set_state(gst::State::Null);
        result
    }
}

#[cfg(all(test, feature = "gst"))]
mod tests {
    use super::*;
    #[test]
    fn inspect_video_audio_without_decoding_video() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures");
        let tracks = inspect(&path.join("tracks.mkv")).unwrap();
        assert_eq!(tracks.len(), 2);
        assert!(tracks[1].track.default);
        assert_eq!(tracks[1].track.title, "Commentary");
        assert_eq!(tracks[1].track.language, "fi");
        assert_eq!(tracks[1].duration.unwrap().as_secs(), 3);
        assert_eq!(tracks[0].duration.unwrap().as_secs(), 2);
        assert!(inspect(&path.join("silent.webm")).unwrap().is_empty());
        for ext in ["avi", "mov", "mp4", "webm"] {
            let streams = inspect(&path.join(format!("tone.{ext}"))).unwrap();
            assert_eq!(streams.len(), 1, "{ext}");
            assert!(
                streams[0].track.default && !streams[0].track.unavailable,
                "{ext}"
            );
            assert!(
                (0.95..1.1).contains(&streams[0].duration.unwrap().as_secs_f64()),
                "{ext}"
            );
        }
    }
}
