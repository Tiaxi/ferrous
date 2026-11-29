// SPDX-License-Identifier: GPL-3.0-or-later

//! Sends the gain tags of a file whose stream `GStreamer` sends without them
//! with the stream, before its first buffer, as a demuxer sends a file's
//! tags. The output's gain stage then applies them as it applies any other
//! file's (see `gain_stage`), also to a gapless successor and to the same
//! file again for Repeat-One, each of which starts a stream of its own.
//!
//! The playback source reads the tags of such a file on its reader, before
//! the file's audio (see `file_source` and `file_gain_tags`). Each stream
//! that a `urisourcebin` parses leaves its `parsebin` through an output
//! pad, where a probe asks the source upstream for the tags once per
//! stream, without reading, and adds them to the stream's tags: to each tag
//! event the parser sends, so that a later tag update keeps them, and as a
//! tag event of their own before the first buffer if the parser sent none
//! by then. A stream that sends gain tags of its own takes none from the
//! file from then on, so its own apply.
//!
//! A source of the `parsebin` reads the file in turn, so by the time a
//! buffer or a tag event that the parser made from the file's data reaches
//! the pad, the reader has read the tags.

use std::sync::{Arc, Mutex, PoisonError};

use gst::prelude::*;
use gstreamer as gst;

use super::collection_order::source_parsebin;
use super::file_source::{gain_tags_upstream, FileSource};
use super::replay_gain::GainTags;

/// Send the gain tags that `GStreamer` leaves out with the streams of the
/// files that `playbin` plays.
pub(crate) fn connect(playbin: &gst::Element) {
    // Before the source starts, which is when it opens its file.
    playbin.connect("source-setup", false, |values| {
        let source = values.get(1)?.get::<gst::Element>().ok()?;
        if let Some(source) = source.downcast_ref::<FileSource>() {
            source.read_gain_tags();
        }
        None
    });
    // Runs when `urisourcebin` adds the `parsebin`, before `parsebin`
    // exposes any pad.
    playbin.connect("deep-element-added", false, |values| {
        let parsebin = source_parsebin(values)?;
        parsebin.connect_pad_added(|_, pad| {
            if pad.direction() == gst::PadDirection::Src {
                add_gain_tags(pad);
            }
        });
        None
    });
}

/// What the probe of an output knows of its current stream.
#[derive(Debug, Default)]
struct StreamGains {
    /// The gain tags that the source read, once it has been asked: none
    /// from a source that read none, or did not answer.
    tags: Option<GainTags>,
    /// Whether the stream's tags have the gains, or a buffer has passed.
    sent: bool,
    /// Whether the stream has sent gain tags of its own.
    has_own: bool,
}

impl StreamGains {
    /// The gain tags of the stream, which the source upstream of `pad` is
    /// asked for once.
    fn tags(&mut self, pad: &gst::Pad) -> GainTags {
        *self
            .tags
            .get_or_insert_with(|| gain_tags_upstream(pad).unwrap_or_default())
    }
}

/// Add the gain tags that the source read to the streams that pass `pad`,
/// an output of a `parsebin`.
fn add_gain_tags(pad: &gst::Pad) {
    let stream = Arc::new(Mutex::new(StreamGains::default()));
    pad.add_probe(
        gst::PadProbeType::EVENT_DOWNSTREAM
            | gst::PadProbeType::BUFFER
            | gst::PadProbeType::BUFFER_LIST,
        move |pad, info| {
            let mut stream = stream.lock().unwrap_or_else(PoisonError::into_inner);
            match &mut info.data {
                Some(gst::PadProbeData::Event(event)) => {
                    let with_gains = match event.view() {
                        gst::EventView::StreamStart(_) => {
                            *stream = StreamGains::default();
                            None
                        }
                        gst::EventView::Tag(tag) if tag.tag().scope() == gst::TagScope::Stream => {
                            stream.sent = true;
                            let gains = stream.tags(pad);
                            // The event this probe pushes has the file's.
                            let own = GainTags::from_tag_list(tag.tag());
                            stream.has_own |= !own.is_empty() && own != gains;
                            (!stream.has_own && !gains.is_empty()).then(|| {
                                let mut tags = tag.tag_owned();
                                gains.add_to(tags.make_mut());
                                gst::event::Tag::builder(tags)
                                    .seqnum(event.seqnum())
                                    .build()
                            })
                        }
                        _ => None,
                    };
                    if let Some(with_gains) = with_gains {
                        *event = with_gains;
                    }
                }
                Some(gst::PadProbeData::Buffer(_) | gst::PadProbeData::BufferList(_))
                    if !stream.sent =>
                {
                    stream.sent = true;
                    let gains = stream.tags(pad);
                    // The tag event passes this probe too.
                    drop(stream);
                    if !gains.is_empty() {
                        let mut tags = stream_tags(pad).unwrap_or_default();
                        gains.add_to(tags.make_mut());
                        pad.push_event(gst::event::Tag::new(tags));
                    }
                }
                _ => {}
            }
            gst::PadProbeReturn::Ok
        },
    );
}

/// The stream tags that `pad` sent last, for a tag event that adds to them
/// rather than replacing them.
fn stream_tags(pad: &gst::Pad) -> Option<gst::TagList> {
    (0..)
        .map_while(|index| pad.sticky_event::<gst::event::Tag>(index))
        .map(|event| event.tag_owned())
        .find(|tags| tags.scope() == gst::TagScope::Stream)
}

#[cfg(test)]
mod tests {
    use std::sync::{Arc, Mutex};

    use gst::prelude::*;
    use gstreamer as gst;

    use super::add_gain_tags;
    use crate::playback::replay_gain::GainTags;

    /// A source pad with the probe, whose upstream reads `file` gains, and
    /// the gain tags of each tag event its peer receives.
    struct Probed {
        src: gst::Pad,
        /// The peer, which a pad does not keep.
        _sink: gst::Pad,
        received: Arc<Mutex<Vec<GainTags>>>,
    }

    fn probed_pad(file: GainTags) -> Probed {
        gst::init().unwrap();
        let src = gst::Pad::builder(gst::PadDirection::Src)
            .query_function(move |_, _, query| {
                // As the source answers through the elements upstream.
                let gst::QueryViewMut::Custom(custom) = query.view_mut() else {
                    return false;
                };
                let structure = custom.structure_mut();
                for (field, value) in [
                    ("track-gain", file.track_gain),
                    ("album-gain", file.album_gain),
                ] {
                    if let Some(value) = value {
                        structure.set(field, value);
                    }
                }
                true
            })
            .build();
        let received = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&received);
        let sink = gst::Pad::builder(gst::PadDirection::Sink)
            .chain_function(|_, _, _| Ok(gst::FlowSuccess::Ok))
            .event_function(move |_, _, event| {
                if let gst::EventView::Tag(tag) = event.view() {
                    recorded
                        .lock()
                        .unwrap()
                        .push(GainTags::from_tag_list(tag.tag()));
                }
                true
            })
            .build();
        src.set_active(true).unwrap();
        sink.set_active(true).unwrap();
        src.link(&sink).unwrap();
        add_gain_tags(&src);
        src.push_event(gst::event::StreamStart::new("stream"));
        src.push_event(gst::event::Caps::new(&gst::Caps::new_empty_simple(
            "audio/x-raw",
        )));
        src.push_event(gst::event::Segment::new(&gst::FormattedSegment::<
            gst::ClockTime,
        >::new()));
        Probed {
            src,
            _sink: sink,
            received,
        }
    }

    fn tag_event(build: impl FnOnce(&mut gst::TagListRef)) -> gst::Event {
        let mut tags = gst::TagList::new();
        build(tags.make_mut());
        gst::event::Tag::new(tags)
    }

    const FILE: GainTags = GainTags {
        track_gain: Some(-6.0),
        track_peak: None,
        album_gain: Some(-9.0),
        album_peak: None,
    };

    #[test]
    fn the_files_gains_go_before_the_first_buffer_and_into_every_tag_event() {
        let Probed {
            src,
            received,
            _sink,
        } = probed_pad(FILE);
        src.push(gst::Buffer::new()).unwrap();
        src.push_event(tag_event(|tags| {
            tags.add::<gst::tags::Title>(&"Tone", gst::TagMergeMode::Append);
        }));
        assert_eq!(*received.lock().unwrap(), [FILE, FILE]);
    }

    #[test]
    fn a_stream_with_gains_of_its_own_takes_none_from_the_file() {
        let Probed {
            src,
            received,
            _sink,
        } = probed_pad(FILE);
        let own = GainTags {
            track_gain: Some(-2.0),
            ..GainTags::default()
        };
        src.push_event(tag_event(|tags| {
            tags.add::<gst::tags::TrackGain>(&-2.0, gst::TagMergeMode::Append);
        }));
        // A later event without the gains leaves the stream's own alone.
        src.push_event(tag_event(|tags| {
            tags.add::<gst::tags::Title>(&"Tone", gst::TagMergeMode::Append);
        }));
        src.push(gst::Buffer::new()).unwrap();
        assert_eq!(*received.lock().unwrap(), [own, GainTags::default()]);
    }

    #[test]
    fn a_stream_from_a_file_without_gains_gets_no_tags() {
        let Probed {
            src,
            received,
            _sink,
        } = probed_pad(GainTags::default());
        src.push(gst::Buffer::new()).unwrap();
        assert!(received.lock().unwrap().is_empty());
    }
}
