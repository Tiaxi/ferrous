// SPDX-License-Identifier: GPL-3.0-or-later

//! A short-lived, clocked PCM stream. The ordinary playbin stays paused.
//! The output requests small blocks. Decode, interpolation and pipeline
//! teardown all run off the engine thread.
use std::collections::VecDeque;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::Duration;

use anyhow::{ensure, Context};
use crossbeam_channel::{bounded, Receiver, Sender};
use gst::prelude::*;
use gstreamer as gst;
use gstreamer_app as app;
use parking_lot::Mutex;

use super::{channel_mix::ChannelMix, volume_level_to_gain, Recording};
use crate::analysis::scrub_pcm::Samples;

#[derive(Clone)]
pub(super) struct Controls {
    pub rate: f64,
    pub volume: f32,
    pub gain: Option<f64>,
    pub mix: ChannelMix,
    pub levels: Arc<[u8]>,
    pub pans: Arc<[i8]>,
    pub layout: Option<super::MoggChannelMode>,
}

#[derive(Clone, Copy, Default)]
pub(super) struct Progress {
    pub position: Duration,
    pub rate: f64,
    pub sampled_at: super::MonotonicTime,
    pub travel: Duration,
}

pub(super) struct Source {
    pub path: PathBuf,
    pub audio_track: u32,
    pub recording: Option<Recording>,
    pub duration: Duration,
    pub sink: String,
    pub device: Option<String>,
}

pub(super) struct Session {
    pub id: u64,
    pub controls: Arc<Mutex<Controls>>,
    pub progress: Arc<Mutex<Progress>>,
    pub updated: Receiver<()>,
    pub failure: Receiver<String>,
    cancel: Sender<()>,
}

impl Drop for Session {
    fn drop(&mut self) {
        let _ = self.cancel.try_send(());
    }
}

impl Session {
    pub fn start(
        id: u64,
        source: Source,
        initial: Progress,
        settings: Controls,
    ) -> anyhow::Result<Self> {
        let controls = Arc::new(Mutex::new(settings));
        let progress = Arc::new(Mutex::new(initial));
        let (cancel, stop) = bounded(1);
        let (notify, updated) = bounded(1);
        let (errors, failure) = bounded(1);
        let session = Self {
            id,
            controls: controls.clone(),
            progress: progress.clone(),
            updated,
            failure,
            cancel,
        };
        std::thread::Builder::new()
            .name("ferrous-scrub".into())
            .spawn(move || {
                if let Err(error) = run(&source, &controls, &progress, &notify, &stop) {
                    let _ = errors.send(format!("{error:#}"));
                }
            })?;
        Ok(session)
    }
}

/// All distances are fractional source frames. Integrate the magnitude
/// before combining reports, even for a reversal within a single block.
struct Head {
    levels: crate::playback::channel_mix::LevelRamp,
    position: f64,
    travel: f64,
    rate: f64,
}

impl Head {
    fn render(&mut self, pcm: &Samples, settings: &Controls, samples: &mut [f32]) {
        // No audio or source travel until the current gain is known.
        let Some(gain) = settings.gain else {
            samples.fill(0.0);
            return;
        };
        self.levels.prepare(&settings.levels, pcm.rate);
        let silent = settings
            .mix
            .silenced(u32::try_from(pcm.channels).expect("at most 64 lanes"));
        let gain = gain * f64::from(volume_level_to_gain(settings.volume));
        // Full forward to full reverse takes 80 ms, independent of how
        // frequently the pointer reports. Ease to silence near rest.
        let step = 1.0 / (0.040 * f64::from(pcm.rate));
        self.position = self.position.min(pcm.end());
        for frame in samples.chunks_exact_mut(pcm.channels) {
            self.rate += (settings.rate - self.rate).clamp(-step, step);
            let next = (self.position + self.rate).clamp(0.0, pcm.end());
            let distance = (next - self.position).abs();
            if distance > 0.0 {
                pcm.interpolate(self.position.min(next), frame);
                // Audio is F32. Round the combined gain only once per frame.
                #[allow(clippy::cast_possible_truncation)]
                let level = (gain * (distance * 50.0).min(1.0)) as f32;
                for (i, sample) in frame.iter_mut().enumerate() {
                    #[allow(clippy::cast_possible_truncation)]
                    let channel_gain = self.levels.next_gain(i) as f32;
                    *sample *= if silent & (1 << i) == 0 {
                        level * channel_gain
                    } else {
                        0.0
                    };
                }
            } else {
                frame.fill(0.0);
            }
            self.travel += distance;
            self.position = next;
        }
    }

    fn progress(&self, pcm: &Samples, previous: Duration) -> Progress {
        let rate = pcm.rate;
        Progress {
            rate: if self.position <= 0.0 || self.position >= pcm.end() {
                0.0
            } else {
                self.rate
            },
            sampled_at: super::MonotonicTime::default(),
            position: Duration::from_secs_f64(self.position / f64::from(rate)),
            travel: previous.saturating_add(Duration::from_secs_f64(self.travel / f64::from(rate))),
        }
    }
}

struct Output(gst::Pipeline);
impl Drop for Output {
    fn drop(&mut self) {
        let _ = self.0.set_state(gst::State::Null);
    }
}

struct Stream {
    output: Output,
    input: app::AppSrc,
    needed: Receiver<()>,
    failed: Receiver<String>,
}

fn open_output(
    source: &Source,
    pcm: &Samples,
    controls: &Arc<Mutex<Controls>>,
) -> anyhow::Result<Stream> {
    let (demand, needed) = bounded(1);
    let channels = u32::try_from(pcm.channels)?;
    let caps = gst::Caps::builder("audio/x-raw")
        .field("format", "F32LE")
        .field("layout", "interleaved")
        .field("rate", i32::try_from(pcm.rate)?)
        .field("channels", i32::try_from(channels)?)
        .field_if(
            "channel-mask",
            gst::Bitmask::new(if pcm.mask == 0 && !crate::mogg::is_mogg(&source.path) {
                gstreamer_audio::AudioChannelPosition::fallback_mask(channels)
            } else {
                pcm.mask
            }),
            channels > 2,
        )
        .build();
    let input = app::AppSrc::builder()
        .caps(&caps)
        .format(gst::Format::Time)
        .callbacks(
            app::AppSrcCallbacks::builder()
                .need_data(move |_, _| {
                    let _ = demand.try_send(());
                })
                .build(),
        )
        .build();
    let convert = gst::ElementFactory::make("audioconvert").build()?;
    let filter = gst::ElementFactory::make("capsfilter").build()?;
    if controls.lock().layout.is_some() || (pcm.mask == 0 && channels > 8) {
        convert.set_property_from_str("input-channels-reorder", "mono");
        convert.set_property_from_str("input-channels-reorder-mode", "unpositioned");
        let controls = Arc::clone(controls);
        super::backend::install_output_layout(
            &input
                .static_pad("src")
                .context("missing scrub source pad")?,
            &convert,
            &filter,
            move || controls.lock().layout,
            |_| {},
        );
    }
    let pan_controls = Arc::clone(controls);
    super::channel_pan::install(
        &convert,
        move || Arc::clone(&pan_controls.lock().pans),
        |_| {},
    )?;
    let resample = gst::ElementFactory::make("audioresample").build()?;
    let sink = gst::ElementFactory::make(&source.sink)
        .name("scrub-output")
        .build()?;
    if source.sink == "pulsesink" {
        super::backend::configure_device(&sink, source.device.as_deref());
        sink.set_property("buffer-time", 20_000_i64);
        sink.set_property("latency-time", 5_000_i64);
        sink.set_property("volume", 1.0_f64);
    }
    if sink.find_property("sync").is_some() {
        sink.set_property("sync", true);
    }
    let output = Output(gst::Pipeline::new());
    let pipeline = &output.0;
    let elements = [
        input.upcast_ref::<gst::Element>(),
        &convert,
        &resample,
        &filter,
        &sink,
    ];
    pipeline.add_many(elements)?;
    gst::Element::link_many(elements)?;
    let bus = pipeline.bus().context("missing output bus")?;
    let (fail, failed) = bounded(1);
    bus.set_sync_handler(move |_, msg| {
        if let gst::MessageView::Error(error) = msg.view() {
            let _ = fail.try_send(error.error().to_string());
        }
        gst::BusSyncReply::Drop
    });
    pipeline.set_state(gst::State::Playing)?;
    Ok(Stream {
        output,
        input,
        needed,
        failed,
    })
}

fn push_block(
    input: &app::AppSrc,
    samples: &[f32],
    start: gst::ClockTime,
    end: gst::ClockTime,
) -> anyhow::Result<()> {
    let mut buffer = gst::Buffer::with_size(std::mem::size_of_val(samples))?;
    {
        let data = buffer.get_mut().context("shared scrub buffer")?;
        data.set_pts(start);
        data.set_duration(end - start);
        let mut map = data.map_writable()?;
        for (dest, sample) in map.as_mut_slice().chunks_exact_mut(4).zip(samples) {
            dest.copy_from_slice(&sample.to_le_bytes());
        }
    }
    input.push_buffer(buffer)?;
    Ok(())
}

fn run(
    source: &Source,
    controls: &Arc<Mutex<Controls>>,
    progress: &Mutex<Progress>,
    notify: &Sender<()>,
    stop: &Receiver<()>,
) -> anyhow::Result<()> {
    let mut pcm = Samples::open(&source.path, source.audio_track, source.duration)?;
    let version = source
        .recording
        .as_ref()
        .and_then(Recording::version)
        .context("the file could not be identified")?;
    ensure!(
        Some(version) == crate::file_identity::FileVersion::read(&source.path),
        "the file changed"
    );
    let initial = *progress.lock();
    let mut head = Head {
        levels: crate::playback::channel_mix::LevelRamp::default(),
        position: initial.position.as_secs_f64() * f64::from(pcm.rate),
        rate: 0.0,
        travel: 0.0,
    };
    let frames = (pcm.rate as usize / 200).clamp(1, 4096);
    let mut samples = vec![0.0_f32; frames * pcm.channels];
    pcm.prepare(head.position, frames, &|| !stop.is_empty())?;
    let Stream {
        output,
        input,
        needed,
        failed,
    } = open_output(source, &pcm, controls)?;
    let pipeline = &output.0;
    let mut pending: VecDeque<(gst::ClockTime, Progress)> = VecDeque::new();
    let mut written = 0_u64;
    let mut last_report = gst::ClockTime::ZERO;
    let rate = pcm.rate;
    let timestamp = |n: u64| {
        gst::ClockTime::from_nseconds(
            n.mul_div_floor(1_000_000_000, u64::from(rate))
                .unwrap_or(u64::MAX - 1),
        )
    };
    loop {
        crossbeam_channel::select! {
            recv(stop) -> _ => return Ok(()),
            recv(failed) -> err => anyhow::bail!("{}", err?),
            recv(needed) -> ready => ready?,
        }
        // Credit blocks that have reached output time, not the prefill
        // discarded on release. Bound the history even for sinks without
        // position queries.
        let rendered = pipeline
            .query_position::<gst::ClockTime>()
            .unwrap_or(gst::ClockTime::ZERO);
        let sampled_at = super::monotonic_now();
        while pending
            .front()
            .is_some_and(|(end, _)| *end <= rendered || pending.len() > 40)
        {
            if let Some((end, mut played)) = pending.pop_front() {
                // A query usually lands between two block boundaries.
                // Date the end of the audible block, not its later delivery
                // to the engine or the rate requested by the pointer.
                let age = rendered.saturating_sub(end).nseconds();
                played.sampled_at =
                    super::MonotonicTime::from_nanos(sampled_at.as_nanos().saturating_sub(age));
                let mut last = progress.lock();
                if last.travel != played.travel || (last.rate != 0.0 && played.rate == 0.0) {
                    *last = played;
                    if end - last_report >= gst::ClockTime::from_mseconds(12) || played.rate == 0.0
                    {
                        let _ = notify.try_send(());
                        last_report = end;
                    }
                }
            }
        }
        pcm.prepare(head.position, frames, &|| !stop.is_empty())?;
        if !stop.is_empty() {
            return Ok(());
        }
        let settings = controls.lock().clone();
        head.render(&pcm, &settings, &mut samples);
        let start = timestamp(written);
        written += frames as u64;
        let end = timestamp(written);
        push_block(&input, &samples, start, end)?;
        pending.push_back((end, head.progress(&pcm, initial.travel)));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scrub_output_obeys_the_clock_and_the_channel_mix() {
        gst::init().unwrap();
        let samples: Vec<i16> = (0_i16..30000).flat_map(|x| [x, -x]).collect();
        let path = crate::analysis::write_test_wave(&samples, 48000, 2);
        let source = Source {
            path: path.clone(),
            audio_track: 0,
            recording: None,
            duration: Duration::ZERO,
            sink: "appsink".into(),
            device: None,
        };
        let mut pcm = Samples::open(&path, 0, Duration::ZERO).unwrap();
        pcm.prepare(12000.0, 240, &|| false).unwrap();
        std::fs::remove_file(path).unwrap();
        let mut settings = Controls {
            rate: -0.5,
            volume: 0.5,
            gain: None,
            mix: ChannelMix::default(),
            levels: Arc::default(),
            pans: Arc::default(),
            layout: None,
        };
        let stream = open_output(&source, &pcm, &Arc::new(Mutex::new(settings.clone()))).unwrap();
        let sink = stream
            .output
            .0
            .by_name("scrub-output")
            .unwrap()
            .downcast::<app::AppSink>()
            .unwrap();
        settings.mix.toggle_mute(1);
        let mut head = Head {
            levels: crate::playback::channel_mix::LevelRamp::default(),
            position: 12000.0,
            travel: 0.0,
            rate: -0.5,
        };
        let mut block = [1.0; 480];
        head.render(&pcm, &settings, &mut block);
        assert!(block.iter().all(|s| s.abs() < f32::EPSILON));
        assert!(head.travel.abs() < f64::EPSILON);
        settings.gain = Some(2.0);
        head.render(&pcm, &settings, &mut block);
        push_block(
            &stream.input,
            &block,
            gst::ClockTime::ZERO,
            gst::ClockTime::from_mseconds(5),
        )
        .unwrap();
        let sample = sink
            .try_pull_sample(gst::ClockTime::from_seconds(5))
            .unwrap();
        let map = sample.buffer().unwrap().map_readable().unwrap();
        assert_eq!(map.len(), block.len() * 4);
        for (i, frame) in (1_u16..).zip(map.chunks_exact(8)) {
            let left = f32::from_le_bytes(frame[..4].try_into().unwrap());
            let right = f32::from_le_bytes(frame[4..].try_into().unwrap());
            assert!((left * 32768.0 - (12000.0 - 0.5 * f32::from(i)) * 0.25).abs() < 0.001);
            assert!(right.abs() < f32::EPSILON);
        }
    }

    #[test]
    fn mogg_scrub_switches_layout_on_a_stereo_device_without_new_input_caps() {
        use super::super::MoggChannelMode::{Automatic, Independent};
        gst::init().unwrap();
        let path =
            PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/channels-6.mogg");
        let pcm = Samples::open(&path, 0, Duration::ZERO).unwrap();
        let source = Source {
            path,
            audio_track: 0,
            recording: None,
            duration: Duration::ZERO,
            sink: "appsink".into(),
            device: None,
        };
        let settings = Arc::new(Mutex::new(Controls {
            rate: 1.0,
            volume: 1.0,
            gain: Some(1.0),
            mix: ChannelMix::default(),
            levels: Arc::default(),
            pans: Arc::default(),
            layout: Some(Independent),
        }));
        let stream = open_output(&source, &pcm, &settings).unwrap();
        let sink = stream
            .output
            .0
            .by_name("scrub-output")
            .unwrap()
            .downcast::<app::AppSink>()
            .unwrap();
        sink.set_caps(Some(
            &gst::Caps::builder("audio/x-raw")
                .field("channels", 2i32)
                .field("format", "F32LE")
                .build(),
        ));
        let block = [0.6f32, 0., 0., 0., 0., 0.].repeat(240);
        for (i, mode) in (0..).zip([Independent, Independent, Automatic, Independent]) {
            if i == 1 {
                settings.lock().pans = Arc::from([100]);
            }
            settings.lock().layout = Some(mode);
            push_block(
                &stream.input,
                &block,
                gst::ClockTime::from_mseconds(i * 5),
                gst::ClockTime::from_mseconds((i + 1) * 5),
            )
            .unwrap();
            let sample = sink
                .try_pull_sample(gst::ClockTime::from_seconds(2))
                .unwrap();
            let map = sample.buffer().unwrap().map_readable().unwrap();
            let left = f32::from_le_bytes(map[..4].try_into().unwrap());
            let right = f32::from_le_bytes(map[4..8].try_into().unwrap());
            if mode == Independent && i > 0 {
                let frames: Vec<_> = map
                    .chunks_exact(8)
                    .map(|frame| f32::from_le_bytes(frame[..4].try_into().unwrap()))
                    .collect();
                assert!(frames.last().unwrap().abs() < 0.0001 && (right - 0.1).abs() < 0.0001);
                if i == 1 {
                    assert!(left > 0.09 && frames.windows(2).all(|pair| pair[0] > pair[1]));
                } else {
                    assert!(left.abs() < 0.0001);
                }
            } else if mode == Independent {
                assert!(
                    (left - 0.1).abs() < 0.0001 && (left - right).abs() < 0.0001,
                    "{left}, {right}"
                );
            } else {
                assert!(left > 0.1 && right.abs() < 0.0001, "{left}, {right}");
            }
        }
    }

    #[test]
    fn scrub_reads_the_selected_video_audio_track() {
        let path =
            PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/tracks.mkv");
        let mut pcm = Samples::open(&path, 1, Duration::ZERO).unwrap();
        // Track one is mono at 440 Hz, the default is stereo at 880 Hz.
        assert_eq!(pcm.channels, 1);
        pcm.prepare(0.0, 4000, &|| false).unwrap();
        let mut samples = [0.0; 4000];
        for (frame, sample) in (0..4000).zip(&mut samples) {
            pcm.interpolate(f64::from(frame), std::slice::from_mut(sample));
        }
        assert!(crate::raw_audio::tone_share(&samples, pcm.rate, 440.0) > 0.95);
    }

    fn render_at(pcm: &Samples, rate: f64, position: f64, block: &mut [f32]) {
        let settings = Controls {
            rate,
            volume: 1.0,
            gain: Some(1.0),
            mix: ChannelMix::default(),
            levels: Arc::default(),
            pans: Arc::default(),
            layout: None,
        };
        let mut head = Head {
            levels: crate::playback::channel_mix::LevelRamp::default(),
            position,
            travel: 0.0,
            rate,
        };
        head.render(pcm, &settings, block);
    }

    #[test]
    fn stereo_to_mono_scrubs_on_both_channels_in_both_directions() {
        let path = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("src/analysis/fixtures/channel-change.mkv");
        let mut pcm = Samples::open(&path, 0, Duration::ZERO).unwrap();
        assert_eq!(pcm.channels, 2);
        // Cross the switch at frame 6912 and compare frames 9000..11000 of the mono tone.
        let matching = [(1.0, 6000.0, 6000), (-1.0, 11000.0, 0)].map(|(rate, position, offset)| {
            pcm.prepare(position, 5000, &|| false).unwrap();
            let mut block = vec![0.0; 10000];
            render_at(&pcm, rate, position, &mut block);
            let mono = &block[offset..offset + 4000];
            let peak = mono
                .chunks_exact(2)
                .max_by(|a, b| a[0].total_cmp(&b[0]))
                .unwrap();
            println!("rate {rate}: {peak:?}");
            assert!(peak[0] > 0.1);
            mono.chunks_exact(2)
                .all(|pair| pair[0].to_bits() == pair[1].to_bits())
        });
        assert_eq!(matching, [true, true]);
    }

    #[test]
    fn slow_scrub_preserves_a_pure_tone_without_high_frequency_images() {
        // A 12 kHz tone sampled at 48 kHz is exactly representable. At
        // 20% the output must contain only 2.4 kHz, even over a tile seam.
        let signal: Vec<i16> = [0, 16384, 0, -16384]
            .into_iter()
            .cycle()
            .take(32768)
            .collect();
        let path = crate::analysis::write_test_wave(&signal, 48000, 1);
        let mut pcm = Samples::open(&path, 0, Duration::ZERO).unwrap();
        pcm.prepare(16384.0, 2000, &|| false).unwrap();
        std::fs::remove_file(path).unwrap();
        for rate in [0.2, -0.2, 0.37, -0.37] {
            let mut block = [0.0; 2000];
            render_at(&pcm, rate, 16384.0 - 1000.0 * rate, &mut block);
            let mut noise = 0.0;
            let mut power = 0.0;
            for (i, sample) in (0..2000).zip(block) {
                let t = f64::from(i - 1000 + i32::from(rate < 0.0)) * rate;
                let expected = 0.5 * (t * std::f64::consts::FRAC_PI_2).sin();
                noise += (f64::from(sample) - expected).powi(2);
                power += expected * expected;
            }
            let residual_db = 10.0 * (noise / power).log10();
            println!("rate {rate}: residual {residual_db:.1} dB");
            assert!(
                residual_db < -80.0,
                "rate {rate}: residual {residual_db:.1} dB"
            );
        }
    }

    #[test]
    fn scrub_renders_both_directions_across_tiles_and_counts_fractional_frames() {
        // A signed ramp through the tile boundary makes both the position
        // and the spacing of samples in the output directly measurable.
        let samples: Vec<i16> = (-16384_i16..16384).flat_map(|x| [x, -x]).collect();
        let path = crate::analysis::write_test_wave(&samples, 48000, 2);
        let mut pcm = Samples::open(&path, 0, Duration::ZERO).unwrap();
        pcm.prepare(16384.0, 2048, &|| false).unwrap();
        std::fs::remove_file(path).unwrap();
        let mut settings = Controls {
            layout: None,
            rate: 0.2,
            volume: 1.0,
            gain: Some(1.0),
            mix: ChannelMix::default(),
            levels: Arc::from([0, 40]),
            pans: Arc::default(),
        };
        let mut head = Head {
            levels: crate::playback::channel_mix::LevelRamp::default(),
            position: 16380.0,
            travel: 0.0,
            rate: 0.2,
        };
        let mut out = [0.0; 80];
        head.render(&pcm, &settings, &mut out);
        for (i, pair) in (0_u16..).zip(out.chunks_exact(2)) {
            let expected = f32::from(i) * 0.2 - 4.0;
            assert!((pair[0] * 32768.0 - expected).abs() < 0.001);
            assert!((pair[0] * 0.1 + pair[1]).abs() < 1e-7);
        }
        assert!((head.travel - 8.0).abs() < 1e-6);
        head.rate = -0.2;
        settings.rate = -0.2;
        settings.mix.toggle_solo(0);
        let mut reverse = [0.0; 80];
        head.render(&pcm, &settings, &mut reverse);
        for (a, b) in out.chunks_exact(2).rev().zip(reverse.chunks_exact(2)) {
            assert!((a[0] - b[0]).abs() < 1e-7);
            assert!(b[1].abs() < f32::EPSILON);
        }
        assert!((head.travel - 16.0).abs() < 1e-6);
        settings.rate = 0.0;
        head.render(&pcm, &settings, &mut reverse);
        assert!(head.rate < 0.0 && head.rate > -0.2);
        head.render(&pcm, &settings, &mut [0.0; 2048]);
        let parked = head.travel;
        head.render(&pcm, &settings, &mut reverse);
        assert!(reverse.iter().all(|sample| sample.abs() < f32::EPSILON));
        assert!((head.travel - parked).abs() < f64::EPSILON);
    }
}
