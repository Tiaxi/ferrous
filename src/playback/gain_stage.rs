// SPDX-License-Identifier: GPL-3.0-or-later

//! The output's `ReplayGain` stage: a probe in the output bin that applies
//! each stream's gain, from the gain tags that travel with the stream.
//!
//! The output bin follows playsink's queue, so the probe sees each stream's
//! items in the order they play, at render time: the start of a stream,
//! then its tags, then its audio. A gapless successor, and the same file
//! again for Repeat-One, starts a new stream with its own tags, so its gain
//! applies from its first sample and the previous stream's gain to its
//! last. A seek starts no new stream and keeps the gain.
//!
//! Auto mode takes the track or the album gain by how each track came to
//! play (see [`TrackPick`]), which travels outside the stream: the engine
//! tells the stage the pick of each track it gives the pipeline, in the
//! order the pipeline plays them, and the stage takes each one up at the
//! start of the next new stream, as it reaches the output. So the pick too
//! changes on the successor's first sample, and a seek keeps it.
//!
//! The stage multiplies the samples itself rather than through a `volume`
//! element, which takes only some formats: with one in the output, a 24-bit
//! FLAC or a big-endian AIFF would be converted even with `ReplayGain` off.
//! With `ReplayGain` off, or at a gain of 1, buffers pass untouched.

use std::collections::VecDeque;
use std::sync::{Arc, Mutex};

use gstreamer as gst;
use gstreamer::prelude::*;
use gstreamer_audio as gst_audio;

use super::replay_gain::{gain_for, AppliedGain, GainTags, ReplayGainSettings, TrackPick};
use super::{channel_mix::LevelRamp, MoggChannelMode, PlaybackSnapshot};

/// What the stage applies, for the engine to report.
#[derive(Debug, Clone, Copy, PartialEq)]
pub(super) struct StageOutput {
    /// The group of the stream that reached the stage last.
    pub group: Option<gst::GroupId>,
    /// Whether that stream's audio has reached the stage, so that the tags
    /// it sends before its audio are in `applied`.
    pub playing: bool,
    /// The gain applied to it, or `None` when `ReplayGain` is off.
    pub applied: Option<AppliedGain>,
}

#[derive(Debug)]
struct StageState {
    settings: ReplayGainSettings,
    /// The gain tags the current stream has sent.
    tags: GainTags,
    /// How the track of the current stream came to play.
    pick: TrackPick,
    /// How the tracks the pipeline was given and whose streams have not
    /// reached the stage came to play, in the order they play.
    pending_picks: VecDeque<(TrackPick, bool, bool)>,
    layout: Option<MoggChannelMode>,
    // The output may be ahead of the engine by one or more gapless starts.
    // Count the same plays as advance_track_token, anchored at each new run.
    output_token: u64,
    // All passes of a repeated entry share its adjustments, including a
    // last edit just as the output starts the next pass.
    first_pass: u64,
    levels: Arc<[u8]>,
    pans: Arc<[i8]>,
    stereo: Option<bool>,
    /// The next stream is the first of a new run.
    run_starting: bool,
    output: StageOutput,
    /// The format of the current stream's samples, from its caps.
    format: Option<gst_audio::AudioInfo>,
    /// The factor the samples are multiplied by, or `None` to leave the
    /// buffers untouched, as when `ReplayGain` is off.
    scale: Option<f64>,
}

/// Shared between the engine, which sets the settings and reads what is
/// applied, and the output's streaming thread, which applies it.
#[derive(Debug)]
pub(super) struct GainStage {
    state: Mutex<StageState>,
}

impl GainStage {
    pub(super) fn new() -> Arc<Self> {
        Arc::new(Self {
            state: Mutex::new(StageState {
                settings: ReplayGainSettings::default(),
                tags: GainTags::default(),
                pick: TrackPick::default(),
                pending_picks: VecDeque::new(),
                layout: None,
                output_token: 0,
                first_pass: 0,
                levels: Arc::default(),
                pans: Arc::default(),
                stereo: None,
                run_starting: false,
                output: StageOutput {
                    group: None,
                    playing: false,
                    applied: None,
                },
                format: None,
                scale: None,
            }),
        })
    }

    /// Apply `settings` from the next buffer on, to the current stream's
    /// tags.
    pub(super) fn set_settings(&self, settings: ReplayGainSettings) {
        self.update(|state| state.settings = settings.clamped());
    }

    /// A new pipeline run starts with a track that came to play by `pick`.
    /// The tracks given to the previous run, whose streams will not reach
    /// the stage, are forgotten. Call it before the run starts.
    pub(super) fn start_run(&self, pick: TrackPick, snapshot: &PlaybackSnapshot) {
        if let Ok(mut state) = self.state.lock() {
            state.pending_picks.clear();
            state.layout = snapshot.mogg_layout();
            state.pending_picks.push_back((pick, true, false));
            state.output_token = snapshot.track_token;
            state.first_pass = snapshot.track_token;
            state.levels = Arc::clone(&snapshot.channel_levels);
            state.pans = Arc::clone(&snapshot.channel_pans);
            state.stereo = None;
            state.run_starting = true;
        }
    }

    /// The pipeline is given a successor that came to play by `pick`, after
    /// the tracks it was given before. Call it before the pipeline can
    /// start the successor's stream.
    pub(super) fn hand_over(&self, pick: TrackPick, repeats_current: bool, mogg: bool) {
        if let Ok(mut state) = self.state.lock() {
            state.pending_picks.push_back((pick, repeats_current, mogg));
        }
    }

    pub(super) fn layout(&self) -> Option<MoggChannelMode> {
        self.state.lock().ok()?.layout
    }

    pub(super) fn pans(&self) -> Arc<[i8]> {
        self.state
            .lock()
            .map(|state| Arc::clone(&state.pans))
            .unwrap_or_default()
    }

    pub(super) fn set_stereo(&self, stereo: bool) {
        if let Ok(mut state) = self.state.lock() {
            state.stereo = Some(stereo);
        }
    }

    /// A pending negotiation or a successor already at the output says
    /// nothing about this play. Keep its last confirmed route until then.
    pub(super) fn stereo_mix(&self, snapshot: &PlaybackSnapshot) -> super::StereoMix {
        use super::StereoMix;
        let Ok(state) = self.state.lock() else {
            return StereoMix::None;
        };
        if state.stereo.is_none() || snapshot.track_token < state.first_pass {
            return snapshot.stereo_mix;
        }
        let Some(format) = &state.format else {
            return StereoMix::None;
        };
        if snapshot.track_token == 0
            || snapshot.track_token > state.output_token
            || state.stereo != Some(true)
            || !(3..=64).contains(&format.channels())
        {
            return StereoMix::None;
        }
        let count = u8::try_from(format.channels()).expect("at most 64 channels");
        if format.is_unpositioned() {
            StereoMix::Unpositioned(count)
        } else {
            StereoMix::Positioned(count)
        }
    }

    pub(super) fn set_channel_settings(&self, snapshot: &PlaybackSnapshot) {
        if let Ok(mut state) = self.state.lock() {
            if (state.first_pass..=state.output_token).contains(&snapshot.track_token) {
                state.layout = snapshot.mogg_layout();
                state.levels = Arc::clone(&snapshot.channel_levels);
                state.pans = Arc::clone(&snapshot.channel_pans);
            }
        }
    }

    /// What the stage applies now.
    pub(super) fn output(&self) -> StageOutput {
        self.state.lock().map_or(
            StageOutput {
                group: None,
                playing: false,
                applied: None,
            },
            |state| state.output,
        )
    }

    /// Change the state and work out the gain again.
    fn update(&self, change: impl FnOnce(&mut StageState)) {
        let Ok(mut state) = self.state.lock() else {
            return;
        };
        change(&mut state);
        state.output.applied = gain_for(&state.settings, &state.tags, state.pick);
        state.scale = state
            .output
            .applied
            .map(|applied| applied.linear)
            .filter(|linear| (linear - 1.0).abs() >= f64::EPSILON);
    }

    fn stream_started(&self, group: Option<gst::GroupId>) {
        self.update(|state| {
            // A file's chained streams share its group, and a seek starts no
            // new stream: only the next track's stream takes its pick. A new
            // run can give its first stream the group of the previous run's.
            let new_run = std::mem::take(&mut state.run_starting);
            if new_run || group.is_none() || group != state.output.group {
                if let Some((pick, repeats_current, mogg)) = state.pending_picks.pop_front() {
                    if !new_run {
                        state.output_token += 1;
                    }
                    if !repeats_current {
                        state.first_pass = state.output_token;
                        state.layout = mogg.then_some(MoggChannelMode::Independent);
                        state.levels = Arc::default();
                        state.pans = Arc::default();
                    }
                    state.pick = pick;
                }
            }
            state.tags = GainTags::default();
            state.output.group = group;
            state.output.playing = false;
        });
    }

    fn tags_arrived(&self, tags: GainTags) {
        if tags == GainTags::default() {
            return;
        }
        self.update(|state| state.tags.merge(tags));
    }

    fn caps_arrived(&self, caps: &gst::CapsRef) {
        let format = gst_audio::AudioInfo::from_caps(caps).ok();
        if let Ok(mut state) = self.state.lock() {
            state.format = format;
        }
    }

    fn apply(&self, ramp: &mut LevelRamp, buffer: &mut gst::Buffer) {
        let (scale, format, channels, rate, levels) = {
            let Ok(mut state) = self.state.lock() else {
                return;
            };
            state.output.playing = true;
            let Some(format) = &state.format else { return };
            (
                state.scale,
                format.format_info(),
                format.channels() as usize,
                format.rate(),
                Arc::clone(&state.levels),
            )
        };
        ramp.prepare(&levels, rate);
        let per_channel = ramp.active();
        if scale.is_none() && !per_channel {
            return;
        }
        let gain = scale.unwrap_or(1.0);
        if let Ok(mut map) = buffer.make_mut().map_writable() {
            let data = map.as_mut_slice();
            if per_channel {
                let mut channel = 0;
                scale_with(data, format, || {
                    let factor = gain * ramp.next_gain(channel);
                    channel = (channel + 1) % channels;
                    factor
                });
            } else {
                scale_samples(data, format, gain);
            }
        }
    }

    /// Apply the gain to the audio that passes `pad`, an output pad of an
    /// element whose output is raw audio.
    pub(super) fn install(self: &Arc<Self>, pad: &gst::Pad) {
        let stage = Arc::downgrade(self);
        // Only this pad's serialized events and audio use the ramp.
        let ramp = parking_lot::Mutex::new(LevelRamp::default());
        pad.add_probe(
            gst::PadProbeType::BUFFER
                | gst::PadProbeType::BUFFER_LIST
                | gst::PadProbeType::EVENT_DOWNSTREAM,
            move |_, info| {
                let Some(stage) = stage.upgrade() else {
                    return gst::PadProbeReturn::Ok;
                };
                match &mut info.data {
                    Some(gst::PadProbeData::Event(event)) => match event.view() {
                        gst::EventView::StreamStart(start) => {
                            stage.stream_started(start.group_id());
                            *ramp.lock() = LevelRamp::default();
                        }
                        gst::EventView::Tag(tag) => {
                            stage.tags_arrived(GainTags::from_tag_list(tag.tag()));
                        }
                        gst::EventView::Caps(caps) => stage.caps_arrived(caps.caps()),
                        _ => {}
                    },
                    Some(gst::PadProbeData::Buffer(buffer)) => {
                        stage.apply(&mut ramp.lock(), buffer);
                    }
                    Some(gst::PadProbeData::BufferList(list)) => {
                        list.make_mut().foreach_mut(|mut buffer, _| {
                            stage.apply(&mut ramp.lock(), &mut buffer);
                            std::ops::ControlFlow::Continue(Some(buffer))
                        });
                    }
                    _ => {}
                }
                gst::PadProbeReturn::Ok
            },
        );
    }
}

/// Multiply the samples in `data`, of `format`, by `gain`. Every sample
/// takes the same gain, so the channels' layout does not matter. Integer
/// samples are rounded and saturate at full scale; float samples are not
/// limited.
pub(super) fn scale_samples(data: &mut [u8], format: gst_audio::AudioFormatInfo, gain: f64) {
    scale_with(data, format, || gain);
}

fn scale_with(data: &mut [u8], format: gst_audio::AudioFormatInfo, mut gain: impl FnMut() -> f64) {
    let big_endian = format.endianness() == gst_audio::AudioEndianness::BigEndian;
    let width = usize::try_from(format.width() / 8).unwrap_or(0);
    if format.is_float() {
        match width {
            4 => {
                for sample in data.chunks_exact_mut(4) {
                    #[allow(clippy::cast_possible_truncation)]
                    let gain = gain() as f32;
                    let bytes: [u8; 4] = sample.try_into().unwrap_or_default();
                    let value = if big_endian {
                        f32::from_be_bytes(bytes)
                    } else {
                        f32::from_le_bytes(bytes)
                    } * gain;
                    sample.copy_from_slice(&if big_endian {
                        value.to_be_bytes()
                    } else {
                        value.to_le_bytes()
                    });
                }
            }
            8 => {
                for sample in data.chunks_exact_mut(8) {
                    let bytes: [u8; 8] = sample.try_into().unwrap_or_default();
                    let value = if big_endian {
                        f64::from_be_bytes(bytes)
                    } else {
                        f64::from_le_bytes(bytes)
                    } * gain();
                    sample.copy_from_slice(&if big_endian {
                        value.to_be_bytes()
                    } else {
                        value.to_le_bytes()
                    });
                }
            }
            _ => {}
        }
        return;
    }
    let depth = format.depth();
    if !(1..=4).contains(&width) || depth == 0 || depth > format.width() {
        return;
    }
    let signed = format.is_signed();
    let half = 1i64 << (depth - 1);
    let mask = if depth == 32 {
        u32::MAX
    } else {
        (1u32 << depth) - 1
    };
    // Integer samples of up to 32 bits are exact in an `f64`.
    #[allow(clippy::cast_precision_loss)]
    let (lowest, highest) = (-half as f64, (half - 1) as f64);
    for sample in data.chunks_exact_mut(width) {
        let mut word = [0u8; 4];
        let raw = if big_endian {
            word[4 - width..].copy_from_slice(sample);
            u32::from_be_bytes(word)
        } else {
            word[..width].copy_from_slice(sample);
            u32::from_le_bytes(word)
        };
        let raw = i64::from(raw & mask);
        let value = if !signed {
            raw - half
        } else if raw >= half {
            // Sign-extend from the sample's depth.
            raw - (half << 1)
        } else {
            raw
        };
        #[allow(clippy::cast_precision_loss)]
        let scaled = (value as f64 * gain()).round().clamp(lowest, highest);
        // In the sample's range, which the clamp keeps it in.
        #[allow(clippy::cast_possible_truncation)]
        let scaled = scaled as i64;
        // Signed samples are written sign-extended over their width, as
        // `audioconvert` writes them; unsigned ones with the upper bits 0.
        let out = if signed {
            i32::try_from(scaled).map_or(0, i32::cast_unsigned)
        } else {
            u32::try_from(scaled + half).unwrap_or(0)
        };
        if big_endian {
            sample.copy_from_slice(&out.to_be_bytes()[4 - width..]);
        } else {
            sample.copy_from_slice(&out.to_le_bytes()[..width]);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::playback::replay_gain::{db_to_linear, GainChoice, GainSource, ReplayGainMode};
    use gst_audio::AudioFormat;

    fn info(format: AudioFormat) -> gst_audio::AudioFormatInfo {
        gst::init().unwrap();
        gst_audio::AudioFormatInfo::from_format(format)
    }

    fn auto_stage() -> Arc<GainStage> {
        gst::init().unwrap();
        let stage = GainStage::new();
        stage.set_settings(ReplayGainSettings {
            mode: ReplayGainMode::Auto,
            ..ReplayGainSettings::default()
        });
        stage
    }

    fn album_and_track_tags() -> GainTags {
        GainTags {
            track_gain: Some(-6.0),
            album_gain: Some(-12.0),
            ..GainTags::default()
        }
    }

    /// The gain Auto chose for the current stream.
    fn chosen(stage: &GainStage) -> Option<GainChoice> {
        stage.output().applied.and_then(|applied| applied.auto)
    }

    /// Start a stream of `group` and send it the gain tags.
    fn start_stream(stage: &GainStage, group: gst::GroupId) {
        stage.stream_started(Some(group));
        stage.tags_arrived(album_and_track_tags());
    }

    #[test]
    fn a_handed_over_pick_waits_for_the_next_stream_to_start() {
        let stage = auto_stage();
        stage.start_run(TrackPick::Other, &PlaybackSnapshot::default());
        let first = gst::GroupId::next();
        start_stream(&stage, first);
        assert_eq!(chosen(&stage), Some(GainChoice::Album));
        let applied = stage.output().applied.unwrap();
        assert_eq!(applied.source, GainSource::Album);

        // The successor's pick changes nothing while the stream plays, nor
        // when a seek or a chained stream of the file starts it again.
        stage.hand_over(TrackPick::Shuffle, false, false);
        stage.tags_arrived(album_and_track_tags());
        assert_eq!(chosen(&stage), Some(GainChoice::Album));
        start_stream(&stage, first);
        assert_eq!(chosen(&stage), Some(GainChoice::Album));

        // It applies from the successor's own stream.
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
        assert_eq!(stage.output().applied.unwrap().source, GainSource::Track);

        // Repeat-One hands the same pick over for each pass.
        stage.hand_over(TrackPick::Shuffle, false, false);
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
        // A stream that the engine handed nothing over for keeps the pick.
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
    }

    #[test]
    fn short_successors_take_their_picks_in_the_order_they_play() {
        let stage = auto_stage();
        // A short track hands over its successors before its own stream
        // reaches the stage.
        stage.start_run(TrackPick::Shuffle, &PlaybackSnapshot::default());
        stage.hand_over(TrackPick::Other, false, false);
        stage.hand_over(TrackPick::Shuffle, false, false);
        let mut choices = Vec::new();
        for _ in 0..3 {
            start_stream(&stage, gst::GroupId::next());
            choices.push(chosen(&stage));
        }
        assert_eq!(
            choices,
            [
                Some(GainChoice::Track),
                Some(GainChoice::Album),
                Some(GainChoice::Track)
            ]
        );
    }

    #[test]
    fn a_new_run_forgets_the_successors_of_the_previous_one() {
        let stage = auto_stage();
        stage.start_run(TrackPick::Other, &PlaybackSnapshot::default());
        start_stream(&stage, gst::GroupId::next());
        // A shuffle pick is handed over, and its stream may even start at
        // the output, before a change drops it and the engine restarts the
        // current track.
        stage.hand_over(TrackPick::Shuffle, false, false);
        stage.hand_over(TrackPick::Shuffle, false, false);
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
        stage.start_run(TrackPick::Other, &PlaybackSnapshot::default());
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(chosen(&stage), Some(GainChoice::Album));
        start_stream(&stage, gst::GroupId::next());
        assert_eq!(
            chosen(&stage),
            Some(GainChoice::Album),
            "no stale pick is left over"
        );
    }

    #[test]
    fn a_new_run_takes_its_pick_also_in_the_group_of_the_previous_run() {
        // playbin3 can give the first stream of a run started after a stop
        // the group of the previous run's stream.
        let stage = auto_stage();
        stage.start_run(TrackPick::Other, &PlaybackSnapshot::default());
        let group = gst::GroupId::next();
        start_stream(&stage, group);
        assert_eq!(chosen(&stage), Some(GainChoice::Album));
        stage.start_run(TrackPick::Shuffle, &PlaybackSnapshot::default());
        start_stream(&stage, group);
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
        // Within the run, the group again is the same stream.
        stage.hand_over(TrackPick::Other, false, false);
        start_stream(&stage, group);
        assert_eq!(chosen(&stage), Some(GainChoice::Track));
    }

    #[test]
    fn a_mode_change_applies_to_how_the_current_track_came_to_play_at_once() {
        gst::init().unwrap();
        let stage = GainStage::new();
        stage.set_settings(ReplayGainSettings {
            mode: ReplayGainMode::Track,
            ..ReplayGainSettings::default()
        });
        stage.start_run(TrackPick::Other, &PlaybackSnapshot::default());
        start_stream(&stage, gst::GroupId::next());
        let applied = stage.output().applied.unwrap();
        assert_eq!((applied.source, applied.auto), (GainSource::Track, None));

        stage.set_settings(ReplayGainSettings {
            mode: ReplayGainMode::Auto,
            ..ReplayGainSettings::default()
        });
        let applied = stage.output().applied.unwrap();
        assert_eq!(
            (applied.source, applied.auto),
            (GainSource::Album, Some(GainChoice::Album))
        );
        assert!((applied.applied_db + 12.0).abs() < 1e-9);
        // The next buffer is scaled by it.
        let scale = stage.state.lock().unwrap().scale;
        assert!(
            scale.is_some_and(|gain| (gain - db_to_linear(-12.0)).abs() < 1e-12),
            "{scale:?}"
        );
    }

    #[test]
    fn integer_samples_are_scaled_rounded_and_saturated() {
        let format = info(AudioFormat::S16le);
        let mut data: Vec<u8> = [1000i16, -1000, 32_000, -32_768, 3]
            .iter()
            .flat_map(|s| s.to_le_bytes())
            .collect();
        scale_samples(&mut data, format, 0.5);
        let out: Vec<i16> = data
            .chunks_exact(2)
            .map(|b| i16::from_le_bytes([b[0], b[1]]))
            .collect();
        // 1.5 rounds away from zero.
        assert_eq!(out, [500, -500, 16_000, -16_384, 2]);

        let mut data: Vec<u8> = [20_000i16, -20_000]
            .iter()
            .flat_map(|s| s.to_le_bytes())
            .collect();
        scale_samples(&mut data, format, 2.0);
        let out: Vec<i16> = data
            .chunks_exact(2)
            .map(|b| i16::from_le_bytes([b[0], b[1]]))
            .collect();
        assert_eq!(out, [i16::MAX, i16::MIN]);
    }

    #[test]
    fn samples_of_24_bits_in_32_keep_their_sign_extension() {
        let format = info(AudioFormat::S2432le);
        let mut data: Vec<u8> = [-4_000_000i32, 4_000_000]
            .iter()
            .flat_map(|s| s.to_le_bytes())
            .collect();
        scale_samples(&mut data, format, 0.5);
        let out: Vec<i32> = data
            .chunks_exact(4)
            .map(|b| i32::from_le_bytes(b.try_into().unwrap()))
            .collect();
        assert_eq!(out, [-2_000_000, 2_000_000]);
        // Full scale for 24 bits, not 32.
        let mut data = 8_000_000i32.to_le_bytes().to_vec();
        scale_samples(&mut data, format, 2.0);
        assert_eq!(i32::from_le_bytes(data.try_into().unwrap()), (1 << 23) - 1);
    }

    #[test]
    fn packed_big_endian_and_unsigned_samples_are_scaled() {
        // S24BE: -2 as three bytes.
        let format = info(AudioFormat::S24be);
        let mut data = vec![0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x64];
        scale_samples(&mut data, format, 0.5);
        assert_eq!(data, [0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x32]);

        // U8: 128 is silence.
        let format = info(AudioFormat::U8);
        let mut data = vec![128, 228, 28];
        scale_samples(&mut data, format, 0.5);
        assert_eq!(data, [128, 178, 78]);

        let format = info(AudioFormat::S16be);
        let mut data = 1000i16.to_be_bytes().to_vec();
        scale_samples(&mut data, format, 0.25);
        assert_eq!(i16::from_be_bytes([data[0], data[1]]), 250);

        let format = info(AudioFormat::S32le);
        let mut data = i32::MIN.to_le_bytes().to_vec();
        scale_samples(&mut data, format, 0.5);
        assert_eq!(i32::from_le_bytes(data.try_into().unwrap()), i32::MIN / 2);
    }

    #[test]
    fn float_samples_are_multiplied() {
        let format = info(AudioFormat::F32le);
        let mut data: Vec<u8> = [0.5f32, -1.0]
            .iter()
            .flat_map(|s| s.to_le_bytes())
            .collect();
        scale_samples(&mut data, format, 0.5);
        let out: Vec<f32> = data
            .chunks_exact(4)
            .map(|b| f32::from_le_bytes(b.try_into().unwrap()))
            .collect();
        assert_eq!(out, [0.25, -0.5]);

        let format = info(AudioFormat::F64be);
        let mut data = 0.5f64.to_be_bytes().to_vec();
        scale_samples(&mut data, format, 3.0);
        assert!((f64::from_be_bytes(data.try_into().unwrap()) - 1.5).abs() < f64::EPSILON);
    }
}
