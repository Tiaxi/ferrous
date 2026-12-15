// SPDX-License-Identifier: GPL-3.0-or-later

use std::fs::File;
use std::io::ErrorKind;
use std::path::Path;

use symphonia::core::audio::{AudioBuffer, AudioBufferRef, Signal};
use symphonia::core::codecs::DecoderOptions;
use symphonia::core::conv::IntoSample;
use symphonia::core::errors::Error as SymphoniaError;
use symphonia::core::formats::FormatOptions;
use symphonia::core::io::MediaSource;
use symphonia::core::sample::Sample;

#[cfg(feature = "gst")]
use gst::prelude::*;
#[cfg(feature = "gst")]
use gstreamer as gst;

#[cfg(feature = "gst")]
use crate::raw_audio::is_raw_surround_file;
#[cfg(feature = "gst")]
use crate::raw_audio::{
    configure_raw_surround_decoding, estimate_duration_from_bitstream, filter_raw_surround_source,
    index_raw_ac3_frames, is_dts_file, prepare_ac3_frames,
};
#[cfg(feature = "gst")]
use gstreamer_app as gst_app;

use super::{
    f64_to_u64_saturating, usize_to_f32_approx, usize_to_u64, SpectrogramViewMode,
    ESTIMATE_COLUMN_FRAMES,
};

#[cfg(feature = "profiling-logs")]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {
        eprintln!($($arg)*);
    };
}

#[cfg(not(feature = "profiling-logs"))]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {};
}

/// How analysis reads files with Symphonia: with gapless trimming, so that
/// an MP3's encoder delay and padding (from its LAME or `FFmpeg` tag) and an
/// Ogg Vorbis file's pre-skip are cut, as playback cuts them, and frame 0 is
/// the first sample that plays. Symphonia 0.5 has no trimming for AAC.
pub(super) fn analysis_format_options() -> FormatOptions {
    FormatOptions {
        enable_gapless: true,
        ..FormatOptions::default()
    }
}

// ---------------------------------------------------------------------------
// SymphoniaFile — output of opening a file with Symphonia
// ---------------------------------------------------------------------------

pub(super) struct SymphoniaFile {
    pub(super) format: Box<dyn symphonia::core::formats::FormatReader>,
    pub(super) decoder: Box<dyn symphonia::core::codecs::Decoder>,
    pub(super) track_id: u32,
    pub(super) native_sample_rate: u64,
    pub(super) native_channels: usize,
    pub(super) length: TrackLength,
}

/// The length assumed for a file that does not tell its own, until decoding
/// it shows more.
const UNKNOWN_LENGTH_SECONDS: u64 = 300;

/// The columns of [`ESTIMATE_COLUMN_FRAMES`] frames a column estimate
/// counts past the end of a track. The estimate sizes the UI's buffers and
/// bounds its view until a session has decoded the end, and the decoder's
/// last columns must not run past it, or the session would take the
/// estimate for too small and double it. The allowance is not part of the
/// track: nothing that places or covers a view may count it.
const ESTIMATE_ALLOWANCE_COLUMNS: u64 = 64;

/// The column estimate of a track of `frames` frames: its columns of
/// [`ESTIMATE_COLUMN_FRAMES`] frames, and [`ESTIMATE_ALLOWANCE_COLUMNS`].
pub(super) fn columns_estimate(frames: u64) -> u32 {
    let columns = frames / (ESTIMATE_COLUMN_FRAMES as u64) + ESTIMATE_ALLOWANCE_COLUMNS;
    u32::try_from(columns).unwrap_or(u32::MAX)
}

/// The length of a file as far as opening it tells.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) struct TrackLength {
    /// The frames the file says it holds, where the track ends; `None` if
    /// it does not tell.
    pub(super) frames: Option<u64>,
    /// The [`columns_estimate`] of those frames, or of a placeholder
    /// length if the file does not tell it. It only sizes the UI's
    /// buffers, and says nothing of where the track ends.
    pub(super) columns: u32,
}

impl TrackLength {
    fn of_frames(frames: Option<u64>, sample_rate: u64) -> Self {
        Self {
            frames,
            columns: columns_estimate(frames.unwrap_or(sample_rate * UNKNOWN_LENGTH_SECONDS)),
        }
    }
}

// ---------------------------------------------------------------------------
// AudioFrames — a batch of interleaved F32 audio frames
// ---------------------------------------------------------------------------

/// A batch of interleaved F32 audio frames from either backend.
pub(super) struct AudioFrames {
    pub(super) samples: Vec<f32>,
    pub(super) first_frame: u64,
    pub(super) frames: usize,
    pub(super) channels: usize,
}

/// An empty queue is not EOF, and a decoder failure is returned as an error.
pub(super) enum AudioRead {
    Frames(AudioFrames),
    Pending,
    Eof,
}

/// Map a channel of the session to a sample in a decoded frame. A stream
/// that switches to mono fills every channel. Other missing channels are silent.
fn source_channel(decoded_channels: usize, channel: usize) -> Option<usize> {
    if decoded_channels == 1 {
        Some(0)
    } else {
        (channel < decoded_channels).then_some(channel)
    }
}

pub(super) fn channel_sample(frame: &[f32], channel: usize) -> f32 {
    source_channel(frame.len(), channel).map_or(0.0, |source| frame[source])
}

impl AudioFrames {
    fn trim_before(&mut self, target_frame: u64) {
        let skip = usize::try_from(target_frame.saturating_sub(self.first_frame))
            .unwrap_or(usize::MAX)
            .min(self.frames);
        self.samples.drain(..skip * self.channels);
        self.frames -= skip;
        self.first_frame = self.first_frame.saturating_add(usize_to_u64(skip));
    }

    /// The whole frames in the batch.
    pub(super) fn analysis_frames(&self) -> usize {
        self.frames.min(self.samples.len() / self.channels.max(1))
    }

    /// Append analysis channel `channel`'s samples from frame `first` of the
    /// batch's [`Self::analysis_frames`] on, whatever the decoder's channel
    /// count: a decoder may produce fewer or more channels than the file's
    /// header said, or change its count mid-stream. Every channel gets every
    /// frame, so their STFTs stay in step: a mono stream fills every channel,
    /// as playback plays it on every speaker, other missing channels are
    /// silent, and extra ones are left out. A downmix averages every decoded
    /// channel.
    pub(super) fn extend_analysis_channel(
        &self,
        out: &mut Vec<f32>,
        channel: usize,
        view_mode: SpectrogramViewMode,
        first: usize,
    ) {
        let decoded_channels = self.channels.max(1);
        let end = self.analysis_frames() * decoded_channels;
        let start = (first * decoded_channels).min(end);
        // Preserve the native sample grid. Skipping samples here aliases ultrasonic
        // energy into the audible spectrum and loses phase at packet boundaries.
        let frames = self.samples[start..end].chunks_exact(decoded_channels);
        match view_mode {
            SpectrogramViewMode::Downmix => {
                let inv_channels = 1.0 / usize_to_f32_approx(decoded_channels);
                out.extend(frames.map(|frame| frame.iter().sum::<f32>() * inv_channels));
            }
            SpectrogramViewMode::PerChannel => match source_channel(decoded_channels, channel) {
                Some(source) => out.extend(frames.map(|frame| frame[source])),
                None => out.resize(out.len() + frames.len(), 0.0),
            },
        }
    }
}

/// Normalize timestamped packets for a continuous STFT timeline. Missing audio
/// advances time as bounded silent batches; overlaps never repeat old frames.
/// Waveform extrema deliberately use the original packets to retain empty gaps.
pub(super) struct AudioTimeline {
    next_frame: u64,
    pending: Option<AudioFrames>,
}

impl AudioTimeline {
    pub(super) fn new(next_frame: u64) -> Self {
        Self {
            next_frame,
            pending: None,
        }
    }

    /// The frame of the file the next frames read start at; after the
    /// last, the end of the file.
    pub(super) fn next_frame(&self) -> u64 {
        self.next_frame
    }

    pub(super) fn read(
        &mut self,
        next: impl FnOnce() -> anyhow::Result<AudioRead>,
    ) -> anyhow::Result<AudioRead> {
        let mut frames = match self
            .pending
            .take()
            .map_or_else(next, |frames| Ok(AudioRead::Frames(frames)))?
        {
            AudioRead::Frames(frames) => frames,
            other => return Ok(other),
        };
        frames.trim_before(self.next_frame);
        if frames.frames == 0 {
            return Ok(AudioRead::Pending);
        }
        if frames.first_frame > self.next_frame {
            let gap =
                usize::try_from((frames.first_frame - self.next_frame).min(4096)).unwrap_or(4096);
            let silence = AudioFrames {
                samples: vec![0.0; gap * frames.channels],
                first_frame: self.next_frame,
                frames: gap,
                channels: frames.channels,
            };
            self.next_frame += usize_to_u64(gap);
            self.pending = Some(frames);
            return Ok(AudioRead::Frames(silence));
        }
        self.next_frame = frames
            .first_frame
            .saturating_add(usize_to_u64(frames.frames));
        Ok(AudioRead::Frames(frames))
    }
}

fn timestamp_frame(ts: u64, numerator: u32, denominator: u32, rate: u32) -> u64 {
    let denominator = u128::from(denominator.max(1));
    let frame =
        (u128::from(ts) * u128::from(numerator) * u128::from(rate) + denominator / 2) / denominator;
    u64::try_from(frame).unwrap_or(u64::MAX)
}

// ---------------------------------------------------------------------------
// AudioFrameSource — unified audio backend for the spectrogram worker
// ---------------------------------------------------------------------------

/// Abstraction over Symphonia and `GStreamer` decode backends so the spectrogram
/// decode loop works identically regardless of which decoder produced the PCM.
pub(super) enum AudioFrameSource {
    Symphonia {
        format: Box<dyn symphonia::core::formats::FormatReader>,
        decoder: Box<dyn symphonia::core::codecs::Decoder>,
        track_id: u32,
        seek_frame: u64,
        /// The file and format to read with `GStreamer` if Symphonia fails
        /// or ends before decoding any audio; cleared once it decodes some.
        #[cfg(feature = "gst")]
        fallback: Option<GstFallback>,
    },
    #[cfg(feature = "gst")]
    Gst {
        pipeline: gst::Pipeline,
        appsink: gst_app::AppSink,
        native_channels: usize,
        sample_rate: u32,
        seek_frame: u64,
        /// Stored for seek-flag selection (DTS needs `KEY_UNIT`).
        path: std::path::PathBuf,
        matroska: Option<MatroskaClock>,
        on_failure: GstFailure,
    },
}

/// Matroska block times are commonly in milliseconds. A decoded packet
/// can be shorter than a tick, and a decoder can interpolate a repeated
/// timestamp before returning to the container clock. Keep the sample
/// count between discontinuities, allowing one tick at each endpoint.
#[cfg(feature = "gst")]
#[derive(Default)]
pub(super) enum MatroskaClock {
    #[default]
    Start,
    Seek(u64),
    Next(u64),
}

#[cfg(feature = "gst")]
impl MatroskaClock {
    /// None means the first indexed cluster was already past the seek.
    /// Read the unindexed prefix from the beginning in that case.
    fn place(&mut self, frame: u64, count: u64, rate: u32, discont: bool) -> Option<u64> {
        let tolerance = u64::from(rate).div_ceil(500);
        let first = match *self {
            Self::Seek(target) if frame > target.saturating_add(tolerance) => {
                *self = Self::Start;
                return None;
            }
            // An accurate seek clips the first buffer at the target. A
            // rounded-up timestamp must not put silence before that buffer.
            Self::Seek(target) if frame > target => target,
            Self::Next(next) if !discont && frame.abs_diff(next) <= tolerance => next,
            _ => frame,
        };
        *self = Self::Next(first.saturating_add(count));
        Some(first)
    }
}

/// What a `GStreamer` source does once its pipeline reports an error.
#[cfg(feature = "gst")]
#[derive(Debug, Default, PartialEq, Eq)]
pub(super) enum GstFailure {
    /// Fail at once, without reading what the decoder queued before it.
    #[default]
    Immediate,
    /// First read what the decoder queued before the error, without waiting
    /// for more, then fail.
    AfterQueuedAudio,
    /// The pipeline failed with this error; reading what it queued before.
    Draining(String),
}

/// What a Symphonia source needs to read its file with `GStreamer` instead.
#[cfg(feature = "gst")]
pub(super) struct GstFallback {
    path: std::path::PathBuf,
    sample_rate: u64,
    channels: usize,
}

impl AudioFrameSource {
    /// Whether the source decodes on a thread of its own, a `GStreamer`
    /// streaming thread, rather than on the thread that reads it.
    pub(super) fn decodes_on_its_own_thread(&self) -> bool {
        match self {
            Self::Symphonia { .. } => false,
            #[cfg(feature = "gst")]
            Self::Gst { .. } => true,
        }
    }

    /// Read native samples with their absolute source position. Seek preroll is
    /// decoded but excluded, so callers never have to guess where a seek landed.
    pub(super) fn next_frames(&mut self) -> anyhow::Result<AudioRead> {
        let (read, target) = match self {
            Self::Symphonia {
                format,
                decoder,
                track_id,
                seek_frame,
                #[cfg(feature = "gst")]
                fallback,
            } => {
                let read = read_symphonia_frames(format, decoder, *track_id);
                #[cfg(feature = "gst")]
                if matches!(read, Ok(AudioRead::Frames(_))) {
                    *fallback = None;
                } else if matches!(read, Err(_) | Ok(AudioRead::Eof)) {
                    if let Some(source) = fallback
                        .take()
                        .and_then(|fallback| fallback.open(*seek_frame))
                    {
                        *self = source;
                        return self.next_frames();
                    }
                }
                (read?, *seek_frame)
            }
            #[cfg(feature = "gst")]
            Self::Gst {
                pipeline,
                appsink,
                native_channels,
                sample_rate,
                seek_frame,
                matroska,
                on_failure,
                ..
            } => (
                read_gstreamer_frames(
                    pipeline,
                    appsink,
                    *native_channels,
                    *sample_rate,
                    matroska.as_mut(),
                    on_failure,
                )?,
                *seek_frame,
            ),
        };
        match read {
            AudioRead::Frames(mut audio) => {
                audio.trim_before(target);
                Ok(if audio.frames == 0 {
                    AudioRead::Pending
                } else {
                    AudioRead::Frames(audio)
                })
            }
            other => Ok(other),
        }
    }

    /// Whether the next session of the file can go on with this source,
    /// seeking it, rather than open the file again: a `GStreamer` source
    /// whose pipeline has not failed. Its parser keeps the seek index of
    /// the file it has read: a fresh `flacparse` or `wavpackparse` that is
    /// sought far reads the file from its start, which takes longer than a
    /// pan moves the view again. A Symphonia source opens in a fraction of
    /// a millisecond, and seeks without reading up to its target.
    pub(super) fn is_worth_keeping(&self) -> bool {
        match self {
            Self::Symphonia { .. } => false,
            #[cfg(feature = "gst")]
            Self::Gst {
                pipeline,
                on_failure,
                ..
            } => *on_failure == GstFailure::Immediate && pipeline_failure(pipeline).is_none(),
        }
    }

    /// Let a `GStreamer` source read the audio its decoder queued before a
    /// failure, before it reports the failure.
    #[cfg(feature = "gst")]
    pub(super) fn read_queued_audio_on_failure(&mut self) {
        if let Self::Gst { on_failure, .. } = self {
            *on_failure = GstFailure::AfterQueuedAudio;
        }
    }

    /// Query the pipeline duration in nanoseconds (`GStreamer` only).
    /// Returns `None` for Symphonia sources or when the duration is unknown.
    #[cfg(feature = "gst")]
    pub(super) fn query_duration_ns(&self) -> Option<u64> {
        match self {
            // The container can outlast the selected track. Its own
            // duration was read at preroll from the audio pad.
            Self::Gst { path, .. } if crate::video::is_video(path) => None,
            Self::Gst { pipeline, .. } => pipeline
                .query_duration::<gst::ClockTime>()
                .map(gst::ClockTime::nseconds),
            Self::Symphonia { .. } => None,
        }
    }

    pub(super) fn seek_to_frame(&mut self, frame: u64, sample_rate: u32) -> anyhow::Result<()> {
        anyhow::ensure!(sample_rate > 0, "invalid sample rate");
        // The decoder may land before this time; integer timestamp trimming
        // below guarantees the exact frame even when f64 rounds the time.
        #[allow(clippy::cast_precision_loss)]
        let seconds = frame as f64 / f64::from(sample_rate);
        self.seek_with_target(seconds, frame)
    }

    fn seek_with_target(&mut self, position_seconds: f64, target: u64) -> anyhow::Result<()> {
        match self {
            Self::Symphonia {
                format,
                decoder,
                track_id,
                seek_frame,
                ..
            } => {
                seek_symphonia(format, *track_id, position_seconds)?;
                decoder.reset();
                *seek_frame = target;
            }
            #[cfg(feature = "gst")]
            Self::Gst {
                pipeline,
                path,
                matroska,
                seek_frame,
                ..
            } => {
                // Seek early enough to decode the overlap packet at a
                // Matroska cue. A late first sample from codec warm-up must
                // not look like a missing prefix. Trim at the original target.
                let start = if matroska.is_some() {
                    (position_seconds - 0.1).max(0.0)
                } else {
                    position_seconds
                };
                let ns = f64_to_u64_saturating(start * 1_000_000_000.0);
                pipeline.seek_simple(
                    spectrogram_seek_flags_for_path(path),
                    gst::ClockTime::from_nseconds(ns),
                )?;
                if let Some(clock) = matroska {
                    *clock = MatroskaClock::Seek(target);
                }
                *seek_frame = target;
            }
        }
        Ok(())
    }
}

fn read_symphonia_frames(
    format: &mut Box<dyn symphonia::core::formats::FormatReader>,
    decoder: &mut Box<dyn symphonia::core::codecs::Decoder>,
    track_id: u32,
) -> anyhow::Result<AudioRead> {
    let packet = match format.next_packet() {
        Ok(packet) => packet,
        Err(SymphoniaError::IoError(err)) if err.kind() == ErrorKind::UnexpectedEof => {
            return Ok(AudioRead::Eof);
        }
        Err(err) => return Err(err.into()),
    };
    if packet.track_id() != track_id {
        return Ok(AudioRead::Pending);
    }
    let audio = match decoder.decode(&packet) {
        Ok(audio) => audio,
        Err(SymphoniaError::DecodeError(_)) => return Ok(AudioRead::Pending),
        Err(err) => return Err(err.into()),
    };
    let spec = *audio.spec();
    let channels = spec.channels.count().max(1);
    let first_frame = packet_first_frame(format.as_ref(), track_id, packet.ts(), spec.rate);
    let samples = interleave_f32(&audio);
    Ok(AudioRead::Frames(AudioFrames {
        frames: samples.len() / channels,
        samples,
        channels,
        first_frame,
    }))
}

/// The first frame of the audio of a packet of track `track_id` with
/// timestamp `ts`, decoded at `rate` Hz.
pub(super) fn packet_first_frame(
    format: &dyn symphonia::core::formats::FormatReader,
    track_id: u32,
    ts: u64,
    rate: u32,
) -> u64 {
    format
        .tracks()
        .iter()
        .find(|track| track.id == track_id)
        .and_then(|track| track.codec_params.time_base)
        .map_or(ts, |base| timestamp_frame(ts, base.numer, base.denom, rate))
}

/// The sample rate and channel count analysis reads a Symphonia track
/// with, as its header tells them.
pub(super) fn symphonia_track_shape(
    params: &symphonia::core::codecs::CodecParameters,
) -> (u64, usize) {
    (
        u64::from(params.sample_rate.unwrap_or(48_000)),
        params.channels.map_or(2, |ch| ch.count().max(1)),
    )
}

/// Convert decoded audio to interleaved F32 samples in one pass, as
/// `SampleBuffer::copy_interleaved_ref` would but straight into the batch.
pub(super) fn interleave_f32(audio: &AudioBufferRef) -> Vec<f32> {
    fn interleave<S: Sample + IntoSample<f32>>(buffer: &AudioBuffer<S>) -> Vec<f32> {
        let channels = buffer.spec().channels.count();
        let mut samples = vec![0.0; buffer.frames() * channels];
        // Write stereo pairs together in one contiguous, vectorizable pass.
        if channels == 2 {
            for ((pair, &left), &right) in samples
                .as_chunks_mut::<2>()
                .0
                .iter_mut()
                .zip(buffer.chan(0))
                .zip(buffer.chan(1))
            {
                *pair = [left.into_sample(), right.into_sample()];
            }
            return samples;
        }
        for channel in 0..channels {
            for (frame, &sample) in samples.chunks_exact_mut(channels).zip(buffer.chan(channel)) {
                frame[channel] = sample.into_sample();
            }
        }
        samples
    }
    match audio {
        AudioBufferRef::U8(buffer) => interleave(buffer),
        AudioBufferRef::U16(buffer) => interleave(buffer),
        AudioBufferRef::U24(buffer) => interleave(buffer),
        AudioBufferRef::U32(buffer) => interleave(buffer),
        AudioBufferRef::S8(buffer) => interleave(buffer),
        AudioBufferRef::S16(buffer) => interleave(buffer),
        AudioBufferRef::S24(buffer) => interleave(buffer),
        AudioBufferRef::S32(buffer) => interleave(buffer),
        AudioBufferRef::F32(buffer) => interleave(buffer),
        AudioBufferRef::F64(buffer) => interleave(buffer),
    }
}

/// The error that `pipeline` reported, if any.
#[cfg(feature = "gst")]
fn pipeline_failure(pipeline: &gst::Pipeline) -> Option<String> {
    let message = pipeline.bus()?.pop_filtered(&[gst::MessageType::Error])?;
    match message.view() {
        gst::MessageView::Error(error) => {
            Some(format!("analysis decoder failed: {}", error.error()))
        }
        _ => None,
    }
}

/// Matroska may start at a nonzero timestamp, even after an accurate
/// seek. Use the same stream time as playback. Other formats retain the
/// timestamp basis of their cached overviews.
#[cfg(feature = "gst")]
fn analysis_time(
    sample: &gst::SampleRef,
    pts: gst::ClockTime,
    matroska: bool,
) -> Option<gst::ClockTime> {
    if !matroska {
        return Some(pts);
    }
    sample
        .segment()?
        .downcast_ref::<gst::ClockTime>()?
        .to_stream_time(pts)
}

#[cfg(feature = "gst")]
fn read_gstreamer_frames(
    pipeline: &gst::Pipeline,
    appsink: &gst_app::AppSink,
    native_channels: usize,
    sample_rate: u32,
    matroska: Option<&mut MatroskaClock>,
    on_failure: &mut GstFailure,
) -> anyhow::Result<AudioRead> {
    if !matches!(on_failure, GstFailure::Draining(_)) {
        if let Some(failure) = pipeline_failure(pipeline) {
            if *on_failure == GstFailure::Immediate {
                anyhow::bail!(failure);
            }
            *on_failure = GstFailure::Draining(failure);
        }
    }
    // A failed pipeline produces no more; read only what it has queued.
    let wait = if matches!(on_failure, GstFailure::Draining(_)) {
        gst::ClockTime::ZERO
    } else {
        gst::ClockTime::from_mseconds(50)
    };
    let Some(sample) = appsink.try_pull_sample(wait) else {
        if let GstFailure::Draining(failure) = on_failure {
            anyhow::bail!("{failure}");
        }
        if !appsink.is_eos() {
            return Ok(AudioRead::Pending);
        }
        // A pipeline that fails ends its stream after it reports the
        // failure, maybe while this read waited: then the stream did not
        // reach the end of the file. Nothing is left in the queue to read.
        if let Some(failure) = pipeline_failure(pipeline) {
            anyhow::bail!(failure);
        }
        return Ok(AudioRead::Eof);
    };
    // The decoder may change its output mid-stream, as an MP3 that goes
    // from stereo to mono does; each buffer has the format of its caps.
    let (channels, rate) =
        sample
            .caps()
            .and_then(|caps| caps.structure(0))
            .map_or((None, None), |structure| {
                (
                    structure
                        .get::<i32>("channels")
                        .ok()
                        .and_then(|channels| usize::try_from(channels).ok())
                        .filter(|&channels| channels > 0),
                    structure
                        .get::<i32>("rate")
                        .ok()
                        .and_then(|rate| u32::try_from(rate).ok()),
                )
            });
    if let Some(rate) = rate.filter(|&rate| rate != sample_rate) {
        // Columns are laid out at the rate the session planned for, which
        // `start_gstreamer_decode` pins its output to.
        anyhow::bail!("the sample rate changes from {sample_rate} Hz to {rate} Hz mid-stream");
    }
    let channels = channels.unwrap_or(native_channels);
    let buffer = sample
        .buffer()
        .ok_or_else(|| anyhow::anyhow!("missing audio buffer"))?;
    let pts = buffer
        .pts()
        .ok_or_else(|| anyhow::anyhow!("missing audio timestamp"))?;
    let Some(time) = analysis_time(&sample, pts, matroska.is_some()) else {
        // A buffer outside the segment does not play. Keep reading.
        return Ok(AudioRead::Pending);
    };
    let frame = timestamp_frame(time.nseconds(), 1, 1_000_000_000, sample_rate);
    let first_frame = if let Some(clock) = matroska {
        let count = usize_to_u64(buffer.size() / 4 / channels);
        let Some(first) = clock.place(
            frame,
            count,
            sample_rate,
            buffer.flags().contains(gst::BufferFlags::DISCONT),
        ) else {
            // Seeking to zero can land on the same late cue. Restart
            // decodebin instead. next_frames trims to the original target,
            // returning control to the worker after every preroll packet.
            pipeline.set_state(gst::State::Null)?;
            pipeline.set_state(gst::State::Playing)?;
            return Ok(AudioRead::Pending);
        };
        first
    } else {
        frame
    };
    let map = buffer.map_readable()?;
    let samples: Vec<f32> = map
        .as_slice()
        .chunks_exact(4)
        .map(|bytes| f32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]))
        .collect();
    Ok(AudioRead::Frames(AudioFrames {
        frames: samples.len() / channels,
        samples,
        channels,
        first_frame,
    }))
}

impl Drop for AudioFrameSource {
    fn drop(&mut self) {
        #[cfg(feature = "gst")]
        if let Self::Gst { pipeline, .. } = self {
            let _ = pipeline.set_state(gst::State::Null);
        }
    }
}

// ---------------------------------------------------------------------------
// File opening functions
// ---------------------------------------------------------------------------

/// Try to open an audio file, first via Symphonia, then falling back to
/// `GStreamer` for formats Symphonia cannot decode (AC3/DTS).
/// Returns `(source, native_sample_rate, native_channels, length)`.
pub(super) fn open_audio_file(path: &Path) -> Option<(AudioFrameSource, u64, usize, TrackLength)> {
    open_selected_audio(path, 0)
}

pub(super) fn open_selected_audio(
    path: &Path,
    audio_track: u32,
) -> Option<(AudioFrameSource, u64, usize, TrackLength)> {
    #[cfg(not(feature = "gst"))]
    let _ = audio_track;
    #[cfg(feature = "gst")]
    if super::prefer_gstreamer(path) {
        gst::init().ok()?;
        configure_raw_surround_decoding();
        return open_selected_pipeline(path, gst::Pipeline::new(), audio_track);
    }
    if let Some(sf) = open_symphonia_file(path) {
        return Some((
            AudioFrameSource::Symphonia {
                format: sf.format,
                decoder: sf.decoder,
                track_id: sf.track_id,
                seek_frame: 0,
                #[cfg(feature = "gst")]
                fallback: Some(GstFallback {
                    path: path.to_path_buf(),
                    sample_rate: sf.native_sample_rate,
                    channels: sf.native_channels,
                }),
            },
            sf.native_sample_rate,
            sf.native_channels,
            sf.length,
        ));
    }
    profile_eprintln!("[spect-worker] Symphonia failed, trying GStreamer fallback");
    #[cfg(feature = "gst")]
    {
        open_gstreamer_file(path)
    }
    #[cfg(not(feature = "gst"))]
    {
        profile_eprintln!("[spect-worker] GStreamer not available (gst feature disabled)");
        None
    }
}

#[cfg(feature = "gst")]
impl GstFallback {
    /// The file read with `GStreamer` from `seek_frame`, if it has the format
    /// Symphonia reported, which the caller has sized its work for.
    fn open(self, seek_frame: u64) -> Option<AudioFrameSource> {
        profile_eprintln!(
            "[analysis] Symphonia decoded nothing of {}, trying GStreamer",
            self.path.display()
        );
        let (mut source, rate, channels, _) = open_gstreamer_file(&self.path)?;
        if rate != self.sample_rate || channels != self.channels {
            return None;
        }
        if seek_frame > 0 {
            source
                .seek_to_frame(seek_frame, u32::try_from(rate).ok()?)
                .ok()?;
        }
        Some(source)
    }
}

/// The format reader of the audio `source` reads, if it is in a format
/// Symphonia reads (see [`super::format_probe`]). The stream ends where the
/// audio does, before tags appended after it.
pub(super) fn probe_audio(
    source: Box<dyn MediaSource>,
) -> symphonia::core::errors::Result<Box<dyn symphonia::core::formats::FormatReader>> {
    super::format_probe::probe_format(source, analysis_format_options())
}

/// Open an audio file with symphonia, returning the format reader,
/// decoder, track info, and an estimated total column count.  A single
/// file open + probe avoids the double-open latency that is visible on
/// network-mounted storage during gapless transitions.
pub(super) fn open_symphonia_file(path: &Path) -> Option<SymphoniaFile> {
    let file = File::open(path).ok()?;
    let format = probe_audio(Box::new(file)).ok()?;
    let track = format.default_track()?;
    let track_id = track.id;
    let (native_sample_rate, native_channels) = symphonia_track_shape(&track.codec_params);
    let length = TrackLength::of_frames(track.codec_params.n_frames, native_sample_rate);
    let audio_decoder = symphonia::default::get_codecs()
        .make(&track.codec_params, &DecoderOptions::default())
        .ok()?;
    Some(SymphoniaFile {
        format,
        decoder: audio_decoder,
        track_id,
        native_sample_rate,
        native_channels,
        length,
    })
}

fn seek_symphonia(
    format: &mut Box<dyn symphonia::core::formats::FormatReader>,
    track_id: u32,
    seek_seconds: f64,
) -> anyhow::Result<()> {
    use symphonia::core::formats::{SeekMode, SeekTo};
    // Compressed decoders need reservoir/overlap history even after an accurate
    // demuxer seek. Decode preroll, then trim by actual packet timestamps.
    let seek_seconds = (seek_seconds - 0.1).max(0.0);
    let time = symphonia::core::units::Time::new(
        f64_to_u64_saturating(seek_seconds),
        seek_seconds.fract(),
    );
    format.seek(
        SeekMode::Accurate,
        SeekTo::Time {
            time,
            track_id: Some(track_id),
        },
    )?;
    Ok(())
}

/// `GStreamer` seek flags for the spectrogram worker.  DTS files need
/// `KEY_UNIT` to avoid decode artifacts after seeking. An accurate seek in
/// a raw AC3 file starts from the parser's index (see
/// `index_raw_ac3_frames`).
#[cfg(feature = "gst")]
fn spectrogram_seek_flags_for_path(path: &Path) -> gst::SeekFlags {
    if is_dts_file(path) {
        gst::SeekFlags::FLUSH | gst::SeekFlags::KEY_UNIT | gst::SeekFlags::SNAP_BEFORE
    } else {
        gst::SeekFlags::FLUSH | gst::SeekFlags::ACCURATE
    }
}

/// Open an audio file with a `GStreamer` pipeline for the spectrogram worker.
/// Returns `(source, native_sample_rate, native_channels, length)`.
///
/// The pipeline is that of [`start_gstreamer_decode`], from a `filesrc`.
#[cfg(feature = "gst")]
pub(super) fn open_gstreamer_file(
    path: &Path,
) -> Option<(AudioFrameSource, u64, usize, TrackLength)> {
    gst::init().ok()?;
    configure_raw_surround_decoding();

    open_gstreamer_pipeline(path, gst::Pipeline::new())
}

#[cfg(feature = "gst")]
fn open_gstreamer_pipeline(
    path: &Path,
    pipeline: gst::Pipeline,
) -> Option<(AudioFrameSource, u64, usize, TrackLength)> {
    open_selected_pipeline(path, pipeline, 0)
}

#[cfg(feature = "gst")]
fn open_selected_pipeline(
    path: &Path,
    pipeline: gst::Pipeline,
    audio_track: u32,
) -> Option<(AudioFrameSource, u64, usize, TrackLength)> {
    prepare_ac3_frames(pipeline.upcast_ref());
    // Seeks in a raw AC3 file read from the second before their target
    // rather than from the last frame read.
    index_raw_ac3_frames(pipeline.upcast_ref());
    let src = gst::ElementFactory::make("filesrc").build().ok()?;
    src.set_property("location", path);
    filter_raw_surround_source(&src);

    let decode = start_gstreamer_decode(path, pipeline, &src, audio_track).ok()?;
    // The parser of a raw AC3/DTS file has seen too few frames to tell its
    // duration yet.
    let duration_ns = decode
        .duration_ns
        .or_else(|| raw_surround_duration_ns(path));
    let total_frames = duration_ns.map(|ns| ns * decode.sample_rate / 1_000_000_000);
    let length = TrackLength::of_frames(total_frames, decode.sample_rate);
    Some((decode.source, decode.sample_rate, decode.channels, length))
}

/// A `GStreamer` decode that [`start_gstreamer_decode`] started.
#[cfg(feature = "gst")]
pub(super) struct GstDecode {
    pub(super) source: AudioFrameSource,
    pub(super) sample_rate: u64,
    pub(super) channels: usize,
    /// The duration the pipeline tells, if it knows it already.
    pub(super) duration_ns: Option<u64>,
}

/// Start decoding what `src`, a source of the file at `path`, reads, at the
/// rate the stream starts at:
/// `src → decodebin → audioconvert → audioresample → capsfilter(F32LE) →
/// appsink(sync=false)`.
///
/// Nothing is resampled at that rate: the resampler passes the audio
/// through untouched, as the spectrogram needs it for its frequency
/// resolution and the overview every sample for its peaks. Where the
/// stream's rate changes mid-stream, as a DTS 96/24 stream's does where its
/// decoder falls back to the 48 kHz core of a damaged frame, the resampler
/// converts the audio at the other rate to it, so the decode keeps one rate
/// and one timeline: analysis lays out its columns at one rate.
/// Connect what `pipeline` needs before it starts, such as the AC3
/// concealment, before calling this. On failure, the pipeline is stopped.
#[cfg(feature = "gst")]
pub(super) fn start_gstreamer_decode(
    path: &Path,
    pipeline: gst::Pipeline,
    src: &gst::Element,
    audio_track: u32,
) -> anyhow::Result<GstDecode> {
    let shutdown = super::gst_lifecycle::PipelineShutdown::new(&pipeline);
    let element = |name: &str| {
        gst::ElementFactory::make(name)
            .build()
            .map_err(|_| anyhow::anyhow!("missing {name} element"))
    };
    let video = crate::video::is_video(path);
    let decodebin = element("decodebin")?;
    let conv = element("audioconvert")?;
    let resample = element("audioresample")?;
    let capsfilter = element("capsfilter")?;
    let caps = gst::Caps::builder("audio/x-raw")
        .field("format", "F32LE")
        .field("layout", "interleaved")
        .build();
    capsfilter.set_property("caps", &caps);

    let appsink = analysis_decode_sink();

    let audio;
    let src = if video {
        audio = gst::Bin::new();
        crate::video::expose_audio(&audio, src, path, audio_track)?;
        audio.upcast_ref::<gst::Element>()
    } else {
        src
    };
    pipeline.add_many([
        src,
        &decodebin,
        &conv,
        &resample,
        &capsfilter,
        appsink.upcast_ref(),
    ])?;
    src.link(&decodebin)?;
    link_audio_decoder(&decodebin, &conv)?;
    gst::Element::link_many([&conv, &resample, &capsfilter, appsink.upcast_ref()])?;

    // Transition to PAUSED so decodebin can negotiate.
    pipeline.set_state(gst::State::Paused)?;
    let _ = pipeline.state(gst::ClockTime::from_seconds(5));

    // Read negotiated format from the appsink pad.
    let negotiated = appsink
        .static_pad("sink")
        .and_then(|pad| pad.current_caps())
        .ok_or_else(|| anyhow::anyhow!("no audio could be decoded from \"{}\"", path.display()))?;
    let structure = negotiated
        .structure(0)
        .ok_or_else(|| anyhow::anyhow!("empty audio caps"))?;
    let sample_rate = structure
        .get::<i32>("rate")
        .ok()
        .and_then(|rate| u32::try_from(rate).ok())
        .filter(|&rate| rate > 0)
        .ok_or_else(|| anyhow::anyhow!("no sample rate in the audio caps"))?;
    let channels = structure
        .get::<i32>("channels")
        .ok()
        .and_then(|channels| usize::try_from(channels).ok())
        .filter(|&channels| channels > 0)
        .ok_or_else(|| anyhow::anyhow!("no channel count in the audio caps"))?;
    let duration_ns = if video {
        crate::video::duration(
            &conv
                .static_pad("sink")
                .ok_or_else(|| anyhow::anyhow!("missing converter pad"))?,
        )
        .and_then(|d| u64::try_from(d.as_nanos()).ok())
    } else {
        pipeline
            .query_duration::<gst::ClockTime>()
            .map(gst::ClockTime::nseconds)
    };
    // Keep the rate the stream starts at, which it negotiated already.
    let caps = gst::Caps::builder("audio/x-raw")
        .field("format", "F32LE")
        .field("layout", "interleaved")
        .field("rate", i32::try_from(sample_rate)?)
        .build();
    capsfilter.set_property("caps", &caps);

    // Transition to PLAYING so the pipeline starts streaming.
    pipeline.set_state(gst::State::Playing)?;

    let source = AudioFrameSource::Gst {
        pipeline,
        appsink,
        native_channels: channels,
        sample_rate,
        seek_frame: 0,
        path: path.to_path_buf(),
        matroska: super::is_matroska(path).then(MatroskaClock::default),
        on_failure: GstFailure::Immediate,
    };

    shutdown.disarm(); // AudioFrameSource::drop now owns pipeline shutdown.
    Ok(GstDecode {
        source,
        sample_rate: u64::from(sample_rate),
        channels,
        duration_ns,
    })
}

#[cfg(feature = "gst")]
fn link_audio_decoder(decodebin: &gst::Element, conv: &gst::Element) -> anyhow::Result<()> {
    // Dynamic pad linking for decodebin → audioconvert.
    let conv_sink_pad = conv
        .static_pad("sink")
        .ok_or_else(|| anyhow::anyhow!("missing audioconvert sink pad"))?;
    decodebin.connect_pad_added(move |_dbin, src_pad| {
        if conv_sink_pad.is_linked() {
            return;
        }
        let Some(caps) = src_pad
            .current_caps()
            .or_else(|| Some(src_pad.query_caps(None)))
        else {
            return;
        };
        let Some(structure) = caps.structure(0) else {
            return;
        };
        if !structure.name().starts_with("audio/") {
            return;
        }
        let _ = src_pad.link(&conv_sink_pad);
    });

    Ok(())
}

/// The duration of a raw AC3/DTS file, from its first frame header and the
/// length of its frames.
#[cfg(feature = "gst")]
pub(super) fn raw_surround_duration_ns(path: &Path) -> Option<u64> {
    if !is_raw_surround_file(path) {
        return None;
    }
    let seconds = estimate_duration_from_bitstream(path)?;
    Some(f64_to_u64_saturating(f64::from(seconds) * 1_000_000_000.0))
}

#[cfg(feature = "gst")]
fn analysis_decode_sink() -> gst_app::AppSink {
    // This pipeline is independent of playback. Backpressure must stop its
    // decoder while analysis parks at the lookahead boundary, without dropping
    // PCM or waiting for queued data when a seek/track change tears it down.
    gst_app::AppSink::builder()
        .sync(false)
        .max_buffers(8)
        .drop(false)
        .wait_on_eos(false)
        .build()
}

// ---------------------------------------------------------------------------
// Utility functions
// ---------------------------------------------------------------------------

pub(super) fn u64_to_u32_saturating(v: u64) -> u32 {
    u32::try_from(v).unwrap_or(u32::MAX)
}

/// Split interleaved frames into `channel_count` analysis channels; see
/// [`AudioFrames::extend_analysis_channel`].
#[cfg(test)]
pub(super) fn deinterleave_samples(
    samples: &[f32],
    frames: usize,
    decoded_channels: usize,
    channel_count: usize,
    view_mode: SpectrogramViewMode,
) -> Vec<Vec<f32>> {
    let audio = AudioFrames {
        samples: samples.to_vec(),
        first_frame: 0,
        frames,
        channels: decoded_channels,
    };
    (0..channel_count)
        .map(|channel| {
            let mut samples = Vec::new();
            audio.extend_analysis_channel(&mut samples, channel, view_mode, 0);
            samples
        })
        .collect()
}

/// The split before [`AudioFrames::extend_analysis_channel`], kept verbatim
/// as the reference the STFT input must match:
///
/// Split interleaved frames of `decoded_channels` into `channel_count`
/// channels of `frames` samples each, whatever the decoder's channel count:
/// a decoder may produce fewer or more channels than the file's header
/// said, or change its count mid-stream. Every channel gets every frame, so
/// their STFTs stay in step: a mono stream fills every channel, as playback
/// plays it on every speaker, other missing channels are silent, and extra
/// ones are left out.
#[cfg(test)]
pub(super) fn reference_deinterleave_samples(
    samples: &[f32],
    frames: usize,
    decoded_channels: usize,
    channel_count: usize,
    view_mode: SpectrogramViewMode,
) -> Vec<Vec<f32>> {
    let decoded_channels = decoded_channels.max(1);
    let frames = frames.min(samples.len() / decoded_channels);
    let frame_samples = |frame: usize| &samples[frame * decoded_channels..][..decoded_channels];
    // Preserve the native sample grid. Skipping samples here aliases ultrasonic
    // energy into the audible spectrum and loses phase at packet boundaries.
    let mut per_channel: Vec<Vec<f32>> = vec![Vec::with_capacity(frames); channel_count];

    match view_mode {
        SpectrogramViewMode::Downmix => {
            let inv_channels = 1.0 / usize_to_f32_approx(decoded_channels);
            if let Some(downmixed) = per_channel.first_mut() {
                downmixed.extend(
                    (0..frames)
                        .map(|frame| frame_samples(frame).iter().sum::<f32>() * inv_channels),
                );
            }
        }
        SpectrogramViewMode::PerChannel => {
            for (ch, channel) in per_channel.iter_mut().enumerate() {
                let source = if decoded_channels == 1 {
                    Some(0)
                } else {
                    (ch < decoded_channels).then_some(ch)
                };
                match source {
                    Some(source) => {
                        channel.extend((0..frames).map(|frame| frame_samples(frame)[source]));
                    }
                    None => channel.resize(frames, 0.0),
                }
            }
        }
    }

    per_channel
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn timeline_fills_gaps_in_bounded_batches_without_reading_ahead() {
        let mut timeline = AudioTimeline::new(0);
        let mut reads = 0;
        let mut samples = Vec::new();
        for expected_frames in [4096, 4096, 1808, 2] {
            let read = timeline
                .read(|| {
                    reads += 1;
                    assert_eq!(reads, 1, "pending packet must be retained through the gap");
                    Ok(AudioRead::Frames(AudioFrames {
                        samples: vec![0.5, -0.5, 0.25, -0.25],
                        first_frame: 10_000,
                        frames: 2,
                        channels: 2,
                    }))
                })
                .expect("normalize gap");
            let AudioRead::Frames(frames) = read else {
                panic!("expected audio");
            };
            assert_eq!(frames.frames, expected_frames);
            assert_eq!(frames.first_frame * 2, usize_to_u64(samples.len()));
            samples.extend(frames.samples);
        }
        assert_eq!(samples.len(), 20_004);
        assert!(samples[..20_000].iter().all(|&sample| sample == 0.0));
        assert_eq!(&samples[20_000..], &[0.5, -0.5, 0.25, -0.25]);
        assert!(matches!(
            timeline.read(|| Ok(AudioRead::Eof)).unwrap(),
            AudioRead::Eof
        ));
    }

    #[test]
    fn timeline_trims_overlap_and_resets_pending_audio_for_a_seek_or_new_file() {
        let mut timeline = AudioTimeline::new(42);
        let read = timeline
            .read(|| {
                Ok(AudioRead::Frames(AudioFrames {
                    samples: vec![0.0, 0.25, 0.5, 0.75],
                    first_frame: 40,
                    frames: 4,
                    channels: 1,
                }))
            })
            .unwrap();
        let AudioRead::Frames(frames) = read else {
            panic!("expected audio");
        };
        assert_eq!(frames.first_frame, 42);
        assert_eq!(frames.samples, [0.5, 0.75]);
        assert!(matches!(
            timeline
                .read(|| Ok(AudioRead::Frames(AudioFrames {
                    samples: vec![1.0],
                    first_frame: 0,
                    frames: 1,
                    channels: 1,
                })))
                .unwrap(),
            AudioRead::Pending
        ));
        timeline
            .read(|| {
                Ok(AudioRead::Frames(AudioFrames {
                    samples: vec![1.0],
                    first_frame: 100_000,
                    frames: 1,
                    channels: 1,
                }))
            })
            .unwrap();
        timeline = AudioTimeline::new(0);
        let read = timeline
            .read(|| {
                Ok(AudioRead::Frames(AudioFrames {
                    samples: vec![-0.5],
                    first_frame: 0,
                    frames: 1,
                    channels: 1,
                }))
            })
            .unwrap();
        let AudioRead::Frames(frames) = read else {
            panic!("expected new source");
        };
        assert_eq!(frames.first_frame, 0);
        assert_eq!(frames.samples, [-0.5]);
    }

    #[cfg(feature = "gst")]
    #[test]
    fn failed_gstreamer_open_stops_pipeline_and_success_transfers_shutdown() {
        gst::init().expect("gstreamer initialization");
        let pipeline = gst::Pipeline::new();
        assert!(open_gstreamer_pipeline(
            Path::new("/missing/analysis-startup.wav"),
            pipeline.clone()
        )
        .is_none());
        assert_eq!(pipeline.current_state(), gst::State::Null);

        let path =
            super::super::waveform_window::tests::write_test_wave(&vec![100; 12_017], 48_000, 1);
        let pipeline = gst::Pipeline::new();
        let (source, _, _, _) = open_gstreamer_pipeline(&path, pipeline.clone()).expect("open wav");
        assert_ne!(pipeline.current_state(), gst::State::Null);
        drop(source);
        assert_eq!(pipeline.current_state(), gst::State::Null);
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[cfg(feature = "gst")]
    #[test]
    fn parked_gstreamer_decoder_backpressures_without_losing_samples() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::sync::Arc;
        use std::time::{Duration, Instant};

        gst::init().expect("gstreamer initialization");
        let pipeline = gst::Pipeline::new();
        let source = gst_app::AppSrc::builder().build();
        let sink = analysis_decode_sink();
        pipeline
            .add_many([source.upcast_ref::<gst::Element>(), sink.upcast_ref()])
            .expect("add source and sink");
        source.link(&sink).expect("link source and sink");
        let delivered = Arc::new(AtomicUsize::new(0));
        let observed = Arc::clone(&delivered);
        sink.static_pad("sink").expect("sink pad").add_probe(
            gst::PadProbeType::BUFFER,
            move |_, _| {
                observed.fetch_add(1, Ordering::Relaxed);
                gst::PadProbeReturn::Ok
            },
        );
        pipeline
            .set_state(gst::State::Playing)
            .expect("start pipeline");
        for value in 0_u8..32 {
            source
                .push_buffer(gst::Buffer::from_mut_slice(vec![value]))
                .expect("queue fixture buffer");
        }
        source.end_of_stream().expect("queue EOF");
        let deadline = Instant::now() + Duration::from_secs(2);
        while delivered.load(Ordering::Relaxed) < 9 && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(1));
        }
        std::thread::sleep(Duration::from_millis(20));
        // Eight queued samples plus one blocked streaming-thread buffer.
        let parked_count = delivered.load(Ordering::Relaxed);
        let mut values = Vec::new();
        for _ in 0..32 {
            if let Some(sample) = sink.try_pull_sample(gst::ClockTime::from_seconds(2)) {
                let buffer = sample.buffer().expect("fixture buffer");
                values.push(buffer.map_readable().expect("read fixture")[0]);
            }
        }
        pipeline.set_state(gst::State::Null).expect("stop pipeline");
        assert_eq!(parked_count, 9);
        assert_eq!(values, (0_u8..32).collect::<Vec<_>>());
    }

    #[cfg(feature = "gst")]
    #[test]
    fn parked_gstreamer_decoder_can_be_cancelled() {
        gst::init().expect("gstreamer initialization");
        let pipeline = gst::Pipeline::new();
        let source = gst_app::AppSrc::builder().build();
        let sink = analysis_decode_sink();
        pipeline
            .add_many([source.upcast_ref::<gst::Element>(), sink.upcast_ref()])
            .expect("add elements");
        source.link(&sink).expect("link elements");
        pipeline.set_state(gst::State::Playing).expect("start");
        for _ in 0..32 {
            source
                .push_buffer(gst::Buffer::from_mut_slice(vec![0_u8; 4]))
                .expect("push");
        }
        source.end_of_stream().expect("EOF");
        // State teardown must release both a full queue and pending EOF even
        // when the analysis consumer has been cancelled and never pulls again.
        pipeline
            .set_state(gst::State::Null)
            .expect("cancel parked decoder");
        assert_eq!(pipeline.current_state(), gst::State::Null);
    }

    /// Where the rate of a stream changes mid-stream, as libav's DTS 96/24
    /// decoder switches between 96 and 48 kHz on contiguous timestamps, the
    /// decode converts the audio at the other rate to the rate the stream
    /// started at, on the stream's timeline: an impulse in each second
    /// lands on its frame, also in the second at 48 kHz, and the audio at
    /// 96 kHz is passed on untouched.
    #[cfg(feature = "gst")]
    #[test]
    fn a_decode_converts_a_stretch_at_another_rate_on_the_stream_timeline() {
        const RATE: usize = 96_000;
        // In seconds; each the time of a 48 kHz frame.
        const IMPULSES: [f64; 6] = [0.2, 0.7125, 1.2, 1.7125, 2.2, 2.7125];

        gst::init().expect("gstreamer initialization");
        let src = gst_app::AppSrc::builder()
            .format(gst::Format::Time)
            // Queue the whole stream: it is pushed before the decode starts.
            .max_bytes(0)
            .build();
        for (part, rate) in [RATE, RATE / 2, RATE].into_iter().enumerate() {
            src.set_caps(Some(
                &gst::Caps::builder("audio/x-raw")
                    .field("format", "F32LE")
                    .field("layout", "interleaved")
                    .field("channels", 1)
                    .field("rate", i32::try_from(rate).expect("rate"))
                    .build(),
            ));
            // Buffers of 10 ms.
            for block in 0..100_u32 {
                let start =
                    f64::from(u32::try_from(part).expect("part")) + f64::from(block) / 100.0;
                let mut samples = vec![0.0_f32; rate / 100];
                for &impulse in &IMPULSES {
                    let offset = ((impulse - start) * rate as f64).round();
                    if (0.0..samples.len() as f64).contains(&offset) {
                        samples[offset as usize] = 1.0;
                    }
                }
                let bytes: Vec<u8> = samples.iter().flat_map(|s| s.to_le_bytes()).collect();
                let mut buffer = gst::Buffer::from_mut_slice(bytes);
                let buffer_ref = buffer.get_mut().expect("writable buffer");
                buffer_ref.set_pts(gst::ClockTime::from_nseconds(f64_to_u64_saturating(
                    start * 1e9,
                )));
                buffer_ref.set_duration(gst::ClockTime::from_mseconds(10));
                src.push_buffer(buffer).expect("queue buffer");
            }
        }
        src.end_of_stream().expect("queue EOF");

        let decode = start_gstreamer_decode(
            Path::new("rate-change.raw"),
            gst::Pipeline::new(),
            src.upcast_ref(),
            0,
        )
        .expect("start decode");
        assert_eq!(decode.sample_rate, 96_000);
        let mut source = decode.source;
        let mut timeline = AudioTimeline::new(0);
        let mut samples = Vec::new();
        loop {
            match timeline.read(|| source.next_frames()).expect("decode") {
                AudioRead::Frames(audio) => {
                    assert_eq!(audio.first_frame, usize_to_u64(samples.len()));
                    samples.extend_from_slice(&audio.samples);
                }
                AudioRead::Pending => {}
                AudioRead::Eof => break,
            }
        }
        assert!(
            samples.len().abs_diff(3 * RATE) <= 1,
            "{} frames",
            samples.len()
        );
        for impulse in IMPULSES {
            let frame = (impulse * RATE as f64).round() as usize;
            let loudest = (frame - 100..frame + 100)
                .max_by(|&a, &b| samples[a].abs().total_cmp(&samples[b].abs()))
                .expect("frames");
            assert_eq!(loudest, frame, "the impulse at {impulse} s");
            if (1.0..2.0).contains(&impulse) {
                assert!(samples[frame] > 0.5, "{}", samples[frame]);
            }
        }
        // Untouched at 96 kHz: nothing but the impulses.
        for (frame, &sample) in samples.iter().enumerate() {
            let seconds = frame as f64 / RATE as f64;
            if !(1.0..2.0).contains(&seconds) {
                let impulse = IMPULSES
                    .iter()
                    .any(|&t| (t * RATE as f64).round() as usize == frame);
                assert_eq!(sample, if impulse { 1.0 } else { 0.0 }, "frame {frame}");
            }
        }
    }

    #[test]
    fn timestamp_conversion_handles_container_timebases_and_nanosecond_rounding() {
        assert_eq!(timestamp_frame(1234, 1, 1000, 48000), 59_232);
        assert_eq!(timestamp_frame(20_833, 1, 1_000_000_000, 48000), 1);
        assert_eq!(
            timestamp_frame(1_000_020_833, 1, 1_000_000_000, 48000),
            48_001
        );
    }

    #[test]
    fn timestamped_preroll_trimming_preserves_channel_alignment() {
        let mut audio = AudioFrames {
            first_frame: 100,
            frames: 3,
            channels: 2,
            samples: vec![1.0, -1.0, 2.0, -2.0, 3.0, -3.0],
        };
        audio.trim_before(102);
        assert_eq!(audio.first_frame, 102);
        assert_eq!(audio.frames, 1);
        assert_eq!(audio.samples, [3.0, -3.0]);
        audio.trim_before(200);
        assert_eq!(audio.frames, 0);
        assert!(audio.samples.is_empty());
    }

    #[cfg(feature = "gst")]
    #[test]
    fn short_matroska_packets_keep_every_sample_until_a_discontinuity() {
        let mut clock = MatroskaClock::Start;
        // Six 80-frame packets per five milliseconds. Placing each by
        // timestamp would alternate between gaps and overlaps.
        for (index, frame) in [0, 96, 176, 192, 288, 384, 480].into_iter().enumerate() {
            assert_eq!(
                clock.place(frame, 80, 96_000, false),
                Some(usize_to_u64(index) * 80)
            );
        }
        assert_eq!(clock.place(600, 80, 96_000, true), Some(600));
        assert_eq!(clock.place(1920, 80, 96_000, false), Some(1920));
        let mut sought = MatroskaClock::Seek(512);
        assert_eq!(sought.place(513, 80, 96_000, true), Some(512));
    }

    #[cfg(feature = "gst")]
    #[test]
    fn matroska_vorbis_seek_just_after_a_cue_keeps_the_index() {
        let path = super::super::tests::encode_tone(
            "mka",
            "vorbisenc ! matroskamux min-index-interval=500000000",
            4,
            48_000,
            1,
        );
        let (mut source, ..) = open_gstreamer_file(&path).unwrap();
        let AudioFrameSource::Gst { pipeline, .. } = &source else {
            unreachable!()
        };
        let pipeline = pipeline.clone();
        let demuxer = || {
            pipeline
                .iterate_recurse()
                .into_iter()
                .filter_map(Result::ok)
                .find(|element| {
                    element
                        .factory()
                        .is_some_and(|f| f.name() == "matroskademux")
                })
                .expect("Matroska demuxer")
        };
        // At 2.56 s, flushing at the preceding cue loses the overlap
        // packet. Restarting from the beginning would rebuild the demuxer.
        let original = demuxer();
        let target = 2560 * 48;
        source.seek_to_frame(target, 48_000).unwrap();
        assert!(!frames_from(&mut source, target, 128).is_empty());
        assert_eq!(demuxer(), original);
        std::fs::remove_file(path).unwrap();
    }

    #[cfg(feature = "gst")]
    #[test]
    fn matroska_seeks_keep_the_unindexed_prefix_on_the_stream_timeline() {
        let path = super::super::tests::encode_tone(
            "mka",
            "matroskamux min-cluster-duration=0 min-index-interval=200000000 cluster-timestamp-offset=93000000",
            1, 48_000, 1,
        );
        // Replace the first CuePoint with an EBML Void of the same size.
        // The first indexed cluster now starts after the first audio.
        let mut bytes = std::fs::read(&path).unwrap();
        let cues = bytes
            .windows(4)
            .rposition(|id| id == [0x1c, 0x53, 0xbb, 0x6b])
            .unwrap();
        let point = bytes[cues + 4..].iter().position(|&id| id == 0xbb).unwrap();
        bytes[cues + 4 + point] = 0xec;
        std::fs::write(&path, bytes).unwrap();

        let (mut source, ..) = open_gstreamer_file(&path).expect("open Matroska");
        let read = |source: &mut AudioFrameSource| {
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
            loop {
                assert!(std::time::Instant::now() < deadline);
                match source.next_frames().unwrap() {
                    AudioRead::Frames(audio) => break audio,
                    AudioRead::Pending => {}
                    AudioRead::Eof => panic!("missing audio"),
                }
            }
        };
        let first = read(&mut source);
        assert_eq!(first.first_frame, 0);
        assert_eq!(read(&mut source).first_frame, usize_to_u64(first.frames));
        for target in [0, 512] {
            source.seek_to_frame(target, 48_000).unwrap();
            let audio = read(&mut source);
            assert_eq!(audio.first_frame, target);
            assert_eq!(
                audio.samples,
                first.samples[usize::try_from(target).unwrap()..]
            );
        }
        std::fs::remove_file(path).unwrap();
    }

    #[cfg(feature = "gst")]
    #[test]
    fn only_matroska_uses_the_segment_and_skips_out_of_segment_timestamps() {
        gst::init().unwrap();
        let mut segment = gst::FormattedSegment::<gst::ClockTime>::new();
        segment.set_start(gst::ClockTime::from_seconds(1));
        let sample = gst::Sample::builder().segment(&segment).build();
        let pts = gst::ClockTime::from_mseconds(900);
        assert_eq!(analysis_time(&sample, pts, false), Some(pts));
        assert_eq!(analysis_time(&sample, pts, true), None);
    }

    #[cfg(feature = "gst")]
    #[test]
    fn matroska_analysis_counts_from_the_segment_origin_even_after_a_seek() {
        let path = super::super::tests::encode_tone(
            "mka",
            "matroskamux cluster-timestamp-offset=93000000",
            1,
            48_000,
            1,
        );
        for seek in [None, Some(24_000)] {
            let (first, samples) = analysis_decode(&path, seek);
            assert_eq!(first, Some(seek.unwrap_or(0)));
            assert!(!samples.is_empty());
        }
        std::fs::remove_file(path).unwrap();
    }

    #[cfg(feature = "gst")]
    #[test]
    fn gstreamer_reads_preserve_pts_and_distinguish_pending_from_eof() {
        gst::init().expect("gstreamer initialization");
        let pipeline = gst::Pipeline::new();
        let producer = gst_app::AppSrc::builder().build();
        let sink = gst_app::AppSink::builder()
            .sync(false)
            .max_buffers(8)
            .build();
        pipeline
            .add_many([producer.upcast_ref::<gst::Element>(), sink.upcast_ref()])
            .expect("add elements");
        producer.link(&sink).expect("link");
        let mut source = AudioFrameSource::Gst {
            pipeline,
            appsink: sink,
            native_channels: 1,
            sample_rate: 48000,
            seek_frame: 48_001,
            path: Path::new("fixture.wav").to_owned(),
            matroska: None,
            on_failure: GstFailure::Immediate,
        };
        let AudioFrameSource::Gst { pipeline, .. } = &source else {
            unreachable!()
        };
        pipeline.set_state(gst::State::Playing).expect("start");
        assert!(matches!(
            source.next_frames().expect("idle read"),
            AudioRead::Pending
        ));
        let bytes: Vec<u8> = [0.25_f32, 0.5, 0.75]
            .into_iter()
            .flat_map(f32::to_le_bytes)
            .collect();
        let mut buffer = gst::Buffer::from_mut_slice(bytes);
        buffer
            .get_mut()
            .expect("unique buffer")
            .set_pts(gst::ClockTime::from_seconds(1));
        producer.push_buffer(buffer).expect("push");
        producer.end_of_stream().expect("EOF");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        let audio = loop {
            assert!(std::time::Instant::now() < deadline, "decoder timed out");
            match source.next_frames().expect("read") {
                AudioRead::Frames(audio) => break audio,
                AudioRead::Pending => {}
                AudioRead::Eof => panic!("premature EOF"),
            }
        };
        assert_eq!(audio.first_frame, 48_001);
        assert_eq!(audio.samples, [0.5, 0.75]);
        assert!(matches!(
            source.next_frames().expect("final read"),
            AudioRead::Eof
        ));
    }

    /// A pipeline that fails ends its stream after it reports the failure.
    /// A read that waits for audio while both come reports the failure, not
    /// the end of the file, whether the source reads what is queued first.
    #[cfg(feature = "gst")]
    #[test]
    fn a_stream_that_ends_after_a_failure_reports_the_failure() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::sync::Arc;

        gst::init().expect("gstreamer initialization");
        for on_failure in [GstFailure::Immediate, GstFailure::AfterQueuedAudio] {
            let pipeline = gst::Pipeline::new();
            let producer = gst_app::AppSrc::builder().build();
            let sink = analysis_decode_sink();
            pipeline
                .add_many([producer.upcast_ref::<gst::Element>(), sink.upcast_ref()])
                .expect("add elements");
            producer.link(&sink).expect("link");
            pipeline.set_state(gst::State::Playing).expect("start");
            let mut source = AudioFrameSource::Gst {
                pipeline,
                appsink: sink,
                native_channels: 1,
                sample_rate: 48_000,
                seek_frame: 0,
                path: Path::new("fixture.wav").to_owned(),
                matroska: None,
                on_failure,
            };
            let reads = Arc::new(AtomicUsize::new(0));
            let counted = Arc::clone(&reads);
            let reader = std::thread::spawn(move || loop {
                let read = source.next_frames();
                if !matches!(read, Ok(AudioRead::Pending)) {
                    return read.map(|read| matches!(read, AudioRead::Eof));
                }
                counted.fetch_add(1, Ordering::SeqCst);
            });
            // Once the reader waits for audio, mostly: a read checks for a
            // failure and then waits 50 ms.
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
            while reads.load(Ordering::SeqCst) == 0 {
                assert!(
                    std::time::Instant::now() < deadline,
                    "the reader never waited"
                );
                std::thread::yield_now();
            }
            let error = gst::message::Error::builder(gst::CoreError::Failed, "injected failure")
                .src(&producer)
                .build();
            producer.post_message(error).expect("post the failure");
            producer.end_of_stream().expect("end the stream");
            let read = reader.join().expect("reader");
            assert!(
                read.is_err(),
                "the failed stream read as complete: {read:?}"
            );
        }
    }

    #[test]
    fn native_rate_spectra_preserve_ultrasonic_tones_and_channel_samples() {
        for rate in [88_200, 96_000, 192_000, 384_000] {
            let frequency = f64::from(rate) * 0.3125;
            let mono: Vec<f32> = (0_u16..8192)
                .map(|frame| {
                    (std::f64::consts::TAU * frequency * f64::from(frame) / f64::from(rate)).sin()
                        as f32
                })
                .collect();
            let stereo: Vec<f32> = mono.iter().flat_map(|&value| [value, -value]).collect();
            let split =
                deinterleave_samples(&stereo, mono.len(), 2, 2, SpectrogramViewMode::PerChannel);
            assert_eq!(split[0], mono);
            assert_eq!(
                split[1],
                mono.iter().map(|value| -value).collect::<Vec<_>>()
            );
            let mixed =
                deinterleave_samples(&stereo, mono.len(), 2, 1, SpectrogramViewMode::Downmix);
            assert!(mixed[0].iter().all(|value| value.abs() < f32::EPSILON));
            let mut stft = super::super::fft::StftComputer::new(8192, 1024);
            stft.enqueue_samples(&split[0]);
            let rows = stft.take_rows(1);
            let peak = rows[0]
                .iter()
                .enumerate()
                .max_by(|a, b| a.1.total_cmp(b.1))
                .expect("spectrum")
                .0;
            assert_eq!(peak, 2560, "native spectrum at {rate} Hz");
        }
    }

    /// A raw AC3 file has no index, and its parser tells the length only
    /// after some frames, while a session needs it for the view it decodes
    /// around: longer than the assumed length, it is past that length that
    /// the bug showed.
    #[cfg(feature = "gst")]
    #[test]
    fn a_raw_file_tells_its_length_when_it_opens() {
        use crate::raw_audio::TEST_AC3;

        let path = std::env::temp_dir().join(format!(
            "ferrous-analysis-raw-length-{}.ac3",
            std::process::id()
        ));
        // 720 repeats of 1.024 s.
        std::fs::write(&path, TEST_AC3.repeat(720)).expect("write fixture");
        let opened = open_audio_file(&path);
        std::fs::remove_file(&path).expect("remove fixture");
        let (_, rate, _, length) = opened.expect("open");
        assert_eq!(rate, 48_000);
        let frames = length.frames.expect("a known length");
        // The frames without the estimate's allowance.
        assert!(frames.abs_diff(720 * 32 * 1536) < 10 * 1024, "{length:?}");
        let expected = 720.0 * 32.0 * 1536.0 / 1024.0 + 64.0;
        assert!(
            (f64::from(length.columns) - expected).abs() < 10.0,
            "{length:?}, expected {expected}"
        );
    }

    #[test]
    fn a_length_the_file_does_not_tell_is_not_known() {
        assert_eq!(
            TrackLength::of_frames(None, 48_000),
            TrackLength {
                frames: None,
                columns: 14_126,
            }
        );
        // The frames as the file tells them; the estimate with its
        // allowance.
        assert_eq!(
            TrackLength::of_frames(Some(48_000), 48_000),
            TrackLength {
                frames: Some(48_000),
                columns: 110,
            }
        );
    }

    #[cfg(feature = "gst")]
    #[test]
    fn ripped_surround_files_decode_completely_for_analysis() {
        use crate::raw_audio::{ripped_surround_bytes, TEST_AC3, TEST_DTS};
        use std::time::{Duration, Instant};

        // A leading partial frame and an appended APEv2 tag; upper case
        // gives the typefinders no extension hint.
        for (stream, ext, expected_frames) in
            [(TEST_AC3, "AC3", 32 * 1536), (TEST_DTS, "dts", 47 * 512)]
        {
            let path = std::env::temp_dir().join(format!(
                "ferrous-analysis-ripped-{}.{ext}",
                std::process::id()
            ));
            std::fs::write(&path, ripped_surround_bytes(stream).0).expect("write fixture");
            let (mut source, rate, channels, _) =
                open_audio_file(&path).unwrap_or_else(|| panic!("open {ext}"));
            assert_eq!((rate, channels), (48_000, 1), "{ext}");

            let mut decoded = 0;
            let deadline = Instant::now() + Duration::from_secs(10);
            loop {
                match source.next_frames().expect("decode") {
                    AudioRead::Frames(frames) => decoded += frames.frames,
                    AudioRead::Pending => assert!(Instant::now() < deadline, "{ext} stalled"),
                    AudioRead::Eof => break,
                }
            }
            drop(source);
            std::fs::remove_file(&path).expect("remove fixture");
            assert_eq!(decoded, expected_frames, "{ext}");
        }
    }

    #[cfg(feature = "gst")]
    #[test]
    fn dts_cd_rips_decode_as_dts_for_analysis() {
        use crate::raw_audio::{
            ripped_dts_cd_bytes, tone_share, TEST_DTS_44K, TEST_DTS_44K_FRAMES,
        };
        use std::time::{Duration, Instant};

        // Its WAV header tells 16-bit stereo PCM, which would decode the
        // DTS stream as noise on two channels.
        let path = crate::paths::test_root().join("analysis-dts-cd.dts");
        std::fs::create_dir_all(path.parent().expect("folder")).expect("folder");
        std::fs::write(&path, ripped_dts_cd_bytes(TEST_DTS_44K).0).expect("write fixture");
        let (mut source, rate, channels, length) = open_audio_file(&path).expect("open");
        assert_eq!((rate, channels), (44_100, 1));
        assert!(length.frames.is_some(), "{length:?}");

        let mut samples = Vec::new();
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(frames) => samples.extend(frames.samples),
                AudioRead::Pending => assert!(Instant::now() < deadline, "stalled"),
                AudioRead::Eof => break,
            }
        }
        drop(source);
        std::fs::remove_file(&path).expect("remove fixture");
        assert_eq!(samples.len(), TEST_DTS_44K_FRAMES);
        // 0.1 s, 44 whole cycles of the 440 Hz tone, from its middle.
        let share = tone_share(&samples[8_820..13_230], 44_100, 440.0);
        assert!(share > 0.9, "the tone has {share} of the power");
    }

    #[cfg(feature = "gst")]
    #[test]
    fn video_analysis_follows_the_selected_tone() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/tracks.mkv");
        for (number, channels, hz) in [(0, 2, 880.0), (1, 1, 440.0), (2, 2, 880.0)] {
            let (mut decoder, rate, count, length) = open_selected_audio(&path, number).unwrap();
            assert_eq!(count, channels);
            assert_eq!(
                length.frames,
                Some(if channels == 1 { 2 * rate } else { 3 * rate })
            );
            let mut samples = Vec::new();
            while samples.len() < 8000 {
                match decoder.next_frames().unwrap() {
                    AudioRead::Frames(frames) => {
                        samples.extend(frames.samples.into_iter().step_by(channels))
                    }
                    AudioRead::Pending => (),
                    AudioRead::Eof => panic!("too short"),
                }
            }
            assert!(crate::raw_audio::tone_share(&samples[..8000], 16000, hz) > 0.95);
        }
    }

    #[cfg(feature = "gst")]
    #[test]
    fn damaged_ac3_frames_are_concealed_for_analysis() {
        use crate::raw_audio::{
            assert_no_burst, with_damaged_frames, SEAMED_FRAME, TEST_AC3, TEST_AC3_FRAMES,
        };
        use std::time::{Duration, Instant};

        let path = std::env::temp_dir().join(format!(
            "ferrous-analysis-damaged-{}.ac3",
            std::process::id()
        ));
        let stream = with_damaged_frames(TEST_AC3, &[SEAMED_FRAME]);
        std::fs::write(&path, stream).expect("write fixture");
        let (mut source, _, _, _) = open_audio_file(&path).expect("open");

        let mut samples = Vec::new();
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(frames) => samples.extend(frames.samples),
                AudioRead::Pending => assert!(Instant::now() < deadline, "stalled"),
                AudioRead::Eof => break,
            }
        }
        drop(source);
        std::fs::remove_file(&path).expect("remove fixture");
        assert_eq!(samples.len(), TEST_AC3_FRAMES * 1536);
        assert_no_burst("analysis", &samples);
    }

    /// The frames of `path` that analysis decodes, from the start or from
    /// a seek to `seek_frame`: the first of them, and their samples.
    #[cfg(feature = "gst")]
    fn analysis_decode(path: &Path, seek_frame: Option<u64>) -> (Option<u64>, Vec<f32>) {
        use std::time::{Duration, Instant};

        let (mut source, rate, _, _) = open_audio_file(path).expect("open");
        if let Some(frame) = seek_frame {
            source
                .seek_to_frame(frame, u32::try_from(rate).expect("rate"))
                .expect("seek");
        }
        let (mut first_frame, mut samples) = (None, Vec::new());
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(frames) => {
                    first_frame = first_frame.or(Some(frames.first_frame));
                    samples.extend(frames.samples);
                }
                AudioRead::Pending => assert!(Instant::now() < deadline, "stalled"),
                AudioRead::Eof => break,
            }
        }
        (first_frame, samples)
    }

    #[cfg(feature = "gst")]
    #[test]
    fn ac3_is_analysed_at_its_full_dynamic_range_from_the_start_and_after_a_seek() {
        use crate::raw_audio::{with_dynamic_range, COMPRESSING_DYNRNG, TEST_AC3};

        let dir = std::env::temp_dir().join(format!(
            "ferrous-analysis-dynamic-range-{}",
            std::process::id()
        ));
        // Only a folder of this test, which it removes.
        std::fs::create_dir(&dir).expect("a new fixture folder");
        let path = dir.join("compressed.ac3");
        std::fs::write(
            &path,
            with_dynamic_range(&TEST_AC3.repeat(4), COMPRESSING_DYNRNG),
        )
        .expect("write fixture");
        for seek_frame in [None, Some(96_000)] {
            let (first_frame, samples) = analysis_decode(&path, seek_frame);
            assert_eq!(first_frame, Some(seek_frame.unwrap_or(0)));
            // Each 0.1 s holds whole cycles of the mono tone, which peaks at
            // 1/8 of full scale; its words would turn it down to 1/32.
            let peaks: Vec<f32> = samples
                .chunks_exact(4_800)
                .map(|chunk| {
                    chunk
                        .iter()
                        .fold(0.0_f32, |peak, sample| peak.max(sample.abs()))
                })
                .collect();
            assert!(
                peaks.len() >= 20,
                "{seek_frame:?}: {} samples",
                samples.len()
            );
            assert!(
                peaks.iter().all(|peak| (peak - 0.125).abs() < 0.01),
                "{seek_frame:?}: {peaks:?}"
            );
        }
        std::fs::remove_dir_all(&dir).expect("remove fixtures");
    }

    /// A WavPack file of `seconds` of a 1 kHz mono tone at 8 kHz, which
    /// keeps the WAV header of its input in its first block, as files the
    /// `wavpack` tool makes from WAV files do.
    #[cfg(feature = "gst")]
    fn encoded_wavpack_tone(seconds: u32) -> Vec<u8> {
        gst::init().expect("GStreamer");
        assert!(
            gst::ElementFactory::find("wavpackenc").is_some(),
            "install the GStreamer good plugins: missing wavpackenc"
        );
        let path = std::env::temp_dir().join(format!(
            "ferrous-decoders-wavpack-tone-{}.wv",
            std::process::id()
        ));
        let pipeline = gst::parse::launch(&format!(
            "audiotestsrc freq=1000 num-buffers={seconds} samplesperbuffer=8000 \
             ! audio/x-raw,format=S16LE,rate=8000,channels=1 ! audioconvert ! wavpackenc \
             ! filesink location=\"{}\"",
            path.display()
        ))
        .expect("encoder");
        pipeline.set_state(gst::State::Playing).expect("encode");
        let message = pipeline.bus().expect("bus").timed_pop_filtered(
            gst::ClockTime::from_seconds(30),
            &[gst::MessageType::Eos, gst::MessageType::Error],
        );
        pipeline.set_state(gst::State::Null).expect("stop");
        assert!(
            matches!(
                message.as_ref().map(|message| message.view()),
                Some(gst::MessageView::Eos(_))
            ),
            "{message:?}"
        );
        let bytes = std::fs::read(&path).expect("encoded tone");
        std::fs::remove_file(path).expect("remove encoded tone");
        bytes
    }

    /// Symphonia's own probe found the WAV header inside such a file and
    /// read its compressed audio as PCM, so the spectrogram and the
    /// waveform showed noise where the file holds a tone.
    #[cfg(feature = "gst")]
    #[test]
    fn wavpack_with_a_wav_header_inside_is_decoded_by_gstreamer() {
        use crate::raw_audio::tone_share;
        use std::time::{Duration, Instant};

        let bytes = encoded_wavpack_tone(2);
        assert!(bytes.starts_with(b"wvpk"));
        assert!(
            bytes[..64].windows(4).any(|window| window == b"RIFF"),
            "the fixture keeps no WAV header"
        );
        let path = std::env::temp_dir().join(format!(
            "ferrous-analysis-wav-header-inside-{}.wv",
            std::process::id()
        ));
        std::fs::write(&path, &bytes).expect("write fixture");

        // The overview reads the file with Symphonia only if this succeeds.
        let file = File::open(&path).expect("open fixture");
        assert!(probe_audio(Box::new(file)).is_err());

        let (mut source, rate, channels, _) = open_audio_file(&path).expect("open");
        assert!(source.decodes_on_its_own_thread(), "not read by GStreamer");
        assert_eq!((rate, channels), (8_000, 1));
        let mut samples = Vec::new();
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(frames) => samples.extend(frames.samples),
                AudioRead::Pending => assert!(Instant::now() < deadline, "stalled"),
                AudioRead::Eof => break,
            }
        }
        drop(source);
        std::fs::remove_file(&path).expect("remove fixture");
        assert_eq!(samples.len(), 16_000);
        let share = tone_share(&samples[4_000..12_000], 8_000, 1_000.0);
        assert!(share > 0.9, "the tone has {share} of the power");
    }

    /// Symphonia reads the formats it has a reader for whatever the file's
    /// extension says.
    #[test]
    fn a_file_symphonia_reads_goes_to_symphonia_under_another_extension() {
        use crate::analysis::format_probe::tests::silent_wav;

        let samples: Vec<i32> = (0..8_000).map(|i| (i % 64) * 256).collect();
        let flac = crate::analysis::test_flac::flac_bytes(&samples, 8_000, 1, 16, None);
        for (name, bytes) in [
            ("flac-named.wv", flac),
            ("wav-named.mp3", silent_wav(8_000)),
        ] {
            let path = std::env::temp_dir()
                .join(format!("ferrous-analysis-{}-{name}", std::process::id()));
            std::fs::write(&path, bytes).expect("write fixture");
            let (source, rate, channels, _) =
                open_audio_file(&path).unwrap_or_else(|| panic!("{name} does not open"));
            assert!(!source.decodes_on_its_own_thread(), "{name}");
            assert_eq!((rate, channels), (8_000, 1), "{name}");
            drop(source);
            std::fs::remove_file(&path).expect("remove fixture");
        }
    }

    #[cfg(feature = "gst")]
    #[test]
    fn mogg_analysis_keeps_the_playback_channel_order_across_a_seek() {
        use crate::audio_fixtures::{MOGG, MOGG_HZ};
        use crate::raw_audio::tone_share;
        for (channels, bytes) in MOGG {
            let path = std::env::temp_dir().join(format!(
                "ferrous-analysis-mogg-{}-{channels}.mogg",
                std::process::id()
            ));
            std::fs::write(&path, bytes).unwrap();
            let metadata = crate::metadata::load_metadata_for_path(&path);
            assert_eq!(metadata.channels, Some(channels as u8));
            assert_eq!(metadata.format_label, "Vorbis");
            let labels = crate::analysis::probe_source_channel_labels(&path);
            if channels == 6 {
                assert_eq!(labels, ["L", "R", "C", "LFE", "RL", "RR"]);
            } else if channels == 8 {
                assert_eq!(labels, ["L", "R", "C", "LFE", "RL", "RR", "SL", "SR"]);
            } else {
                assert!(labels.iter().all(String::is_empty), "{labels:?}");
            }
            for start in [0, 38_400] {
                let (first, decoded) = analysis_decode(&path, (start > 0).then_some(start));
                assert_eq!(first, Some(start));
                let seconds = start as f64 / 48_000.;
                let window = crate::analysis::waveform_window::decode_waveform_window(
                    &path,
                    seconds,
                    seconds + 0.25,
                    12_000,
                )
                .unwrap();
                assert_eq!(window.channel_count as usize, channels);
                assert_eq!(window.frames_per_point, 1);
                for (i, &hz) in MOGG_HZ[..channels].iter().enumerate() {
                    let samples: Vec<_> = decoded
                        .chunks_exact(channels)
                        .map(|frame| frame[i])
                        .collect();
                    let wave: Vec<_> = window
                        .extrema
                        .chunks_exact(2 * channels)
                        .map(|frame| frame[2 * i])
                        .collect();
                    for lane in [&samples, &wave] {
                        let section = &lane[4800..9600];
                        assert!(
                            tone_share(section, 48000, hz) > 0.95,
                            "{channels} ch, {hz} Hz"
                        );
                        let peak = section.iter().copied().fold(0f32, f32::max);
                        assert_eq!(peak > 0.1, start == 0, "peak {peak}");
                    }
                }
            }
            std::fs::remove_file(path).unwrap();
        }
    }

    #[test]
    fn decoded_audio_interleaves_as_a_sample_buffer_would_for_every_format() {
        use symphonia::core::audio::{AsAudioBufferRef, AudioBuffer, Channels, SampleBuffer};
        use symphonia::core::conv::FromSample;
        use symphonia::core::sample::{i24, u24};

        fn check<S>(capacity: usize, frames: usize, channels: Channels)
        where
            S: Sample + FromSample<f64> + IntoSample<f32>,
            AudioBuffer<S>: AsAudioBufferRef,
        {
            let spec = symphonia::core::audio::SignalSpec::new(44_100, channels);
            let mut decoded = AudioBuffer::<S>::new(usize_to_u64(capacity), spec);
            decoded.render_reserved(Some(frames));
            for channel in 0..channels.count() {
                for (frame, sample) in decoded.chan_mut(channel).iter_mut().enumerate() {
                    let phase = f64::from(u32::try_from(frame * 7 + channel * 3).unwrap());
                    *sample = S::from_sample((phase * 0.37).sin() * 0.999);
                }
            }
            let mut expected = SampleBuffer::<f32>::new(usize_to_u64(capacity), spec);
            expected.copy_interleaved_ref(decoded.as_audio_buffer_ref());
            let actual = interleave_f32(&decoded.as_audio_buffer_ref());
            assert!(
                actual
                    .iter()
                    .map(|sample| sample.to_bits())
                    .eq(expected.samples().iter().map(|sample| sample.to_bits())),
                "{} frames of {} channels",
                frames,
                channels.count()
            );
        }

        let stereo = Channels::FRONT_LEFT | Channels::FRONT_RIGHT;
        let surround = stereo
            | Channels::FRONT_CENTRE
            | Channels::LFE1
            | Channels::REAR_LEFT
            | Channels::REAR_RIGHT;
        for (capacity, frames, channels) in [
            (1_152, 1_152, stereo),
            (4_096, 1_000, surround),
            (64, 64, Channels::FRONT_LEFT),
            (16, 0, surround),
        ] {
            check::<u8>(capacity, frames, channels);
            check::<u16>(capacity, frames, channels);
            check::<u24>(capacity, frames, channels);
            check::<u32>(capacity, frames, channels);
            check::<i8>(capacity, frames, channels);
            check::<i16>(capacity, frames, channels);
            check::<i24>(capacity, frames, channels);
            check::<i32>(capacity, frames, channels);
            check::<f32>(capacity, frames, channels);
            check::<f64>(capacity, frames, channels);
        }
    }

    #[test]
    fn every_channel_gets_every_frame_whatever_the_decoder_produces() {
        let per_channel = |samples: &[f32], decoded, planned| {
            deinterleave_samples(
                samples,
                samples.len() / decoded,
                decoded,
                planned,
                SpectrogramViewMode::PerChannel,
            )
        };
        // Mono plays on every speaker.
        assert_eq!(
            per_channel(&[0.1, 0.2, 0.3], 1, 2),
            [vec![0.1, 0.2, 0.3], vec![0.1, 0.2, 0.3]]
        );
        // Channels the decoder does not produce are silent, and the ones a
        // view has no room for are left out.
        assert_eq!(
            per_channel(&[0.1, -0.1, 0.2, -0.2], 2, 3),
            [vec![0.1, 0.2], vec![-0.1, -0.2], vec![0.0, 0.0]]
        );
        assert_eq!(
            per_channel(&[0.1, -0.1, 0.5, 0.2, -0.2, 0.5], 3, 2),
            [vec![0.1, 0.2], vec![-0.1, -0.2]]
        );
        assert_eq!(
            deinterleave_samples(
                &[0.25, 0.75, 0.5, 1.0],
                2,
                2,
                1,
                SpectrogramViewMode::Downmix
            ),
            [vec![0.5, 0.75]]
        );
    }

    /// The frame of the loudest sample `source` decodes, and how many it
    /// decodes.
    fn loudest_frame(mut source: AudioFrameSource) -> (u64, u64) {
        let mut loudest = (0.0_f32, 0);
        let mut frames = 0;
        for _ in 0..100_000 {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(audio) => {
                    for (offset, frame) in audio.samples.chunks_exact(audio.channels).enumerate() {
                        let peak = frame.iter().fold(0.0_f32, |peak, &s| peak.max(s.abs()));
                        if peak > loudest.0 {
                            loudest = (peak, audio.first_frame + usize_to_u64(offset));
                        }
                    }
                    frames = audio.first_frame + usize_to_u64(audio.frames);
                }
                AudioRead::Pending => {}
                AudioRead::Eof => return (loudest.1, frames),
            }
        }
        panic!("no end of file");
    }

    /// A copy of `gapless-click.mp3` that no other test shares: tests run in
    /// parallel, and each removes its copy.
    fn gapless_click_mp3() -> std::path::PathBuf {
        static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let path = std::env::temp_dir().join(format!(
            "ferrous-decoders-gapless-click-{}-{}.mp3",
            std::process::id(),
            NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
        ));
        std::fs::write(&path, include_bytes!("fixtures/gapless-click.mp3")).expect("fixture");
        path
    }

    /// Whether `GStreamer` has a decoder for MPEG-1 Layer III audio, which
    /// some installations leave out.
    #[cfg(feature = "gst")]
    fn gstreamer_decodes_mp3() -> bool {
        gst::init().expect("GStreamer");
        let caps = gst::Caps::builder("audio/mpeg")
            .field("mpegversion", 1)
            .field("layer", 3)
            .build();
        gst::ElementFactory::factories_with_type(
            gst::ElementFactoryType::DECODER | gst::ElementFactoryType::MEDIA_AUDIO,
            gst::Rank::MARGINAL,
        )
        .iter()
        .any(|factory| factory.can_sink_any_caps(&caps))
    }

    /// `gapless-click.mp3` is 0.4 s of 44.1 kHz audio with a click at 0.2 s,
    /// frame 8,820. Its LAME tag gives the encoder's delay, 1,105 frames
    /// with the decoder's, and padding, which playback cuts.
    #[test]
    fn mp3_encoder_delay_and_padding_are_cut_as_playback_cuts_them() {
        let path = gapless_click_mp3();
        let (source, rate, _, _) = open_audio_file(&path).expect("open");
        assert!(matches!(source, AudioFrameSource::Symphonia { .. }));
        assert_eq!(rate, 44_100);
        let (click, frames) = loudest_frame(source);
        assert!(click.abs_diff(8_820) <= 4, "the click is at frame {click}");
        assert_eq!(frames, 17_640);

        // A seek lands on the same timeline.
        let (mut source, ..) = open_audio_file(&path).expect("open");
        source.seek_to_frame(4_410, 44_100).expect("seek");
        let (click, _) = loudest_frame(source);
        assert!(click.abs_diff(8_820) <= 4, "after a seek at frame {click}");
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// `count` frames of `source` from `first` on, reading on from where
    /// it is.
    #[cfg(feature = "gst")]
    fn frames_from(source: &mut AudioFrameSource, first: u64, count: usize) -> Vec<f32> {
        let mut samples = Vec::new();
        for _ in 0..1_000_000 {
            match source.next_frames().expect("decode") {
                AudioRead::Frames(audio) => {
                    let skip = usize::try_from(first.saturating_sub(audio.first_frame))
                        .unwrap()
                        .min(audio.frames);
                    samples.extend_from_slice(&audio.samples[skip * audio.channels..]);
                    if samples.len() >= count * audio.channels {
                        samples.truncate(count * audio.channels);
                        return samples;
                    }
                }
                AudioRead::Pending => {}
                AudioRead::Eof => panic!("the file ended before frame {first}"),
            }
        }
        panic!("frame {first} was never decoded");
    }

    /// Seek the raw AC3 file of `bytes`, whose audio is `audio_len` bytes
    /// long, to `target`, and assert that the seek reads less than a
    /// quarter of the bytes up to it, `up_to_target`, and decodes there what
    /// reading the whole file does.
    #[cfg(feature = "gst")]
    fn assert_far_ac3_seek_decodes_as_reading_on(
        name: &str,
        bytes: &[u8],
        target: u64,
        up_to_target: u64,
    ) {
        use crate::raw_audio::wait_until_indexed;
        use std::sync::atomic::{AtomicU64, Ordering};
        use std::sync::Arc;

        let path = std::env::temp_dir().join(format!(
            "ferrous-decoders-{name}-{}.ac3",
            std::process::id()
        ));
        std::fs::write(&path, bytes).expect("fixture");
        // Two frames after the target, where the decoder has the same
        // overlap from its previous frame either way.
        let compared = target + 2 * 1_536;

        let (mut whole, rate, ..) = open_gstreamer_file(&path).expect("open");
        assert_eq!(rate, 48_000);
        let expected = frames_from(&mut whole, compared, 4_800);
        drop(whole);

        let (mut source, ..) = open_gstreamer_file(&path).expect("open");
        let AudioFrameSource::Gst { pipeline, .. } = &source else {
            panic!("not read with GStreamer");
        };
        let parser = pipeline
            .iterate_recurse()
            .into_iter()
            .filter_map(Result::ok)
            .find(|element| element.factory().is_some_and(|f| f.name() == "ac3parse"))
            .expect("AC3 parser");
        let received = Arc::new(AtomicU64::new(0));
        let counted = Arc::clone(&received);
        parser.static_pad("sink").expect("sink").add_probe(
            gst::PadProbeType::BUFFER,
            move |_, info| {
                if let Some(buffer) = info.buffer() {
                    counted.fetch_add(usize_to_u64(buffer.size()), Ordering::Relaxed);
                }
                gst::PadProbeReturn::Ok
            },
        );
        wait_until_indexed(&path);
        let before = received.load(Ordering::Relaxed);
        source.seek_to_frame(target, 48_000).expect("seek");
        let after_seek = frames_from(&mut source, compared, 4_800);
        let read = received.load(Ordering::Relaxed) - before;
        assert!(
            read < up_to_target / 4,
            "{name}: the seek read {read} bytes; the file holds {up_to_target} up to the target"
        );
        assert_eq!(after_seek.len(), expected.len());
        let largest_difference = after_seek
            .iter()
            .zip(&expected)
            .map(|(a, b)| (a - b).abs())
            .fold(0.0_f32, f32::max);
        assert!(
            largest_difference < 1e-4,
            "{name}: differs by {largest_difference}"
        );
        drop(source);
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// A raw AC3 file's parser gets a seek index, so a far seek reads from
    /// the second before its target and decodes the same audio there as
    /// reading the whole file does.
    #[cfg(feature = "gst")]
    #[test]
    fn far_seek_in_raw_ac3_reads_little_and_decodes_the_audio_at_its_target() {
        use crate::raw_audio::{ripped_surround_bytes, TEST_AC3};

        let (bytes, audio) = ripped_surround_bytes(&TEST_AC3.repeat(150));
        // 120.0105 s, past the frames read after the open.
        assert_far_ac3_seek_decodes_as_reading_on(
            "ac3-index",
            &bytes,
            5_760_504,
            usize_to_u64(audio.len()) * 120 / 154,
        );
    }

    /// `seconds` of an 880 Hz mono tone at 48 kHz as raw AC3 at `bitrate`
    /// bit/s.
    #[cfg(feature = "gst")]
    fn encoded_ac3_tone(bitrate: u32, seconds: u32) -> Vec<u8> {
        gst::init().expect("GStreamer");
        let path = std::env::temp_dir().join(format!(
            "ferrous-decoders-ac3-tone-{bitrate}-{}.ac3",
            std::process::id()
        ));
        let pipeline = gst::parse::launch(&format!(
            "audiotestsrc freq=880 num-buffers={} samplesperbuffer=1536 \
             ! audio/x-raw,rate=48000,channels=1 ! audioconvert ! avenc_ac3 bitrate={bitrate} \
             ! filesink location=\"{}\"",
            seconds * 48_000 / 1_536,
            path.display()
        ))
        .expect("encoder");
        pipeline.set_state(gst::State::Playing).expect("encode");
        let message = pipeline.bus().expect("bus").timed_pop_filtered(
            gst::ClockTime::from_seconds(30),
            &[gst::MessageType::Eos, gst::MessageType::Error],
        );
        pipeline.set_state(gst::State::Null).expect("stop");
        assert!(
            matches!(
                message.as_ref().map(|message| message.view()),
                Some(gst::MessageView::Eos(_))
            ),
            "{message:?}"
        );
        let bytes = std::fs::read(&path).expect("encoded tone");
        std::fs::remove_file(path).expect("remove encoded tone");
        bytes
    }

    /// The index of a raw AC3 file whose bitrate changes follows its frames,
    /// though its first, middle and last frames lie where frames of one
    /// bitrate would put them.
    #[cfg(feature = "gst")]
    #[test]
    fn far_seek_in_raw_ac3_whose_bitrate_changes_decodes_the_audio_at_its_target() {
        use crate::raw_audio::TEST_AC3;

        // 32 kbit/s frames of 128 bytes, 64 kbit/s frames of 256, then 32
        // kbit/s ones again.
        let doubled = encoded_ac3_tone(64_000, 5);
        let mut bytes = TEST_AC3.repeat(10);
        bytes.extend_from_slice(&doubled);
        bytes.extend_from_slice(&TEST_AC3.repeat(160));
        let doubled_frames = doubled.len() / 256;
        assert_eq!(doubled.len() % 256, 0);
        // The middle and last 128-byte units start 32 kbit/s frames, as
        // they would in a file of 32 kbit/s frames throughout.
        let units = bytes.len() / 128;
        for unit in [units / 2, units - 1] {
            assert_eq!(bytes[unit * 128..][..2], [0x0B, 0x77]);
            assert_eq!(bytes[unit * 128 + 4], TEST_AC3[4]);
        }
        // 150.0105 s, in the last section.
        let target = 7_200_504;
        let target_frame = usize::try_from(target / 1_536).unwrap();
        let up_to_target = 128 * (target_frame - doubled_frames) + doubled.len();
        assert_far_ac3_seek_decodes_as_reading_on(
            "ac3-index-mixed",
            &bytes,
            target,
            usize_to_u64(up_to_target),
        );
    }

    /// `GStreamer`, which plays the file, puts the click at the same frame.
    #[cfg(feature = "gst")]
    #[test]
    fn gstreamer_cuts_the_same_mp3_encoder_delay() {
        if !gstreamer_decodes_mp3() {
            eprintln!(
                "SKIPPED: GStreamer has no MP3 decoder here, so playback's trimming is unknown"
            );
            return;
        }
        let path = gapless_click_mp3();
        let (source, ..) = open_gstreamer_file(&path).expect("open");
        let (click, frames) = loudest_frame(source);
        assert!(click.abs_diff(8_820) <= 4, "the click is at frame {click}");
        assert_eq!(frames, 17_640);
        std::fs::remove_file(path).expect("remove fixture");
    }
}
