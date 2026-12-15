// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::Path;

use super::decoders::channel_sample;
use super::f64_to_u64_saturating;
use super::waveform_pyramid::SUMMARY_FRAMES;
use super::waveform_service::{with_session, PcmTile, WaveformSession, TILE_FRAMES};

const MAX_WINDOW_POINTS: usize = 65_536;

#[derive(Debug, Clone)]
pub(crate) struct WaveformWindow {
    pub(crate) sample_rate_hz: u32,
    pub(crate) channel_count: u16,
    pub(crate) start_seconds: f64,
    pub(crate) end_seconds: f64,
    pub(crate) frames_per_point: u32,
    /// Interleaved `[minimum, maximum]` pairs for every point and channel.
    /// At sample resolution `minimum == maximum == sample`.
    pub(crate) extrema: Vec<f32>,
    /// Extrema of the arithmetic channel mix, computed before aggregation.
    pub(crate) downmix_extrema: Vec<f32>,
}

struct WindowAccumulator {
    start_frame: u64,
    end_frame: u64,
    frames_per_point: u64,
    channels: usize,
    minima: Vec<f32>,
    maxima: Vec<f32>,
    seen: Vec<bool>,
    downmix_minima: Vec<f32>,
    downmix_maxima: Vec<f32>,
}

impl WindowAccumulator {
    fn new(start_frame: u64, end_frame: u64, max_points: usize, channels: usize) -> Self {
        let requested_frames = end_frame.saturating_sub(start_frame).max(1);
        let point_limit = u64::try_from(max_points.clamp(1, MAX_WINDOW_POINTS)).unwrap_or(1);
        let frames_per_point = requested_frames
            .div_ceil(point_limit)
            .max(1)
            .checked_next_power_of_two()
            .unwrap_or(u64::MAX);
        // Anchor every aggregation bin to the track's absolute sample grid.
        // Sliding windows with the same resolution must describe their shared
        // samples identically or cache handoffs make the waveform pulse.
        let remainder = start_frame % frames_per_point;
        let aligned_start_frame = if remainder == 0 {
            start_frame
        } else {
            start_frame.saturating_add(frames_per_point - remainder)
        }
        .min(end_frame.saturating_sub(1));
        let aligned_frames = end_frame.saturating_sub(aligned_start_frame).max(1);
        let point_count_u64 = aligned_frames.div_ceil(frames_per_point);
        let point_count = usize::try_from(point_count_u64)
            .unwrap_or(MAX_WINDOW_POINTS)
            .min(MAX_WINDOW_POINTS);
        let value_count = point_count.saturating_mul(channels);
        Self {
            start_frame: aligned_start_frame,
            end_frame,
            frames_per_point,
            channels,
            minima: vec![f32::INFINITY; value_count],
            maxima: vec![f32::NEG_INFINITY; value_count],
            seen: vec![false; value_count],
            downmix_minima: vec![f32::INFINITY; point_count],
            downmix_maxima: vec![f32::NEG_INFINITY; point_count],
        }
    }

    fn push_interleaved(&mut self, first_frame: u64, samples: &[f32], decoded_channels: usize) {
        if decoded_channels == 0 {
            return;
        }
        for (local_frame, frame) in samples.chunks_exact(decoded_channels).enumerate() {
            let frame_index =
                first_frame.saturating_add(u64::try_from(local_frame).unwrap_or(u64::MAX));
            if frame_index < self.start_frame || frame_index >= self.end_frame {
                continue;
            }
            let point_u64 = (frame_index - self.start_frame) / self.frames_per_point;
            let Ok(point) = usize::try_from(point_u64) else {
                continue;
            };
            let mut sum = 0.0;
            for channel in 0..self.channels {
                let value = channel_sample(frame, channel).clamp(-1.0, 1.0);
                sum += value;
                let index = point.saturating_mul(self.channels).saturating_add(channel);
                let Some(minimum) = self.minima.get_mut(index) else {
                    continue;
                };
                *minimum = minimum.min(value);
                if let Some(maximum) = self.maxima.get_mut(index) {
                    *maximum = maximum.max(value);
                }
                if let Some(seen) = self.seen.get_mut(index) {
                    *seen = true;
                }
            }
            let mixed = sum / super::usize_to_f32_approx(self.channels);
            if let Some(minimum) = self.downmix_minima.get_mut(point) {
                *minimum = minimum.min(mixed);
            }
            if let Some(maximum) = self.downmix_maxima.get_mut(point) {
                *maximum = maximum.max(mixed);
            }
        }
    }

    fn push_pcm(&mut self, tile: &PcmTile) {
        for frames in &tile.segments {
            self.push_interleaved(frames.first_frame, &frames.samples, frames.channels);
        }
    }

    fn push_summary(&mut self, first_frame: u64, extrema: &[[f32; 2]]) {
        if first_frame < self.start_frame || first_frame >= self.end_frame {
            return;
        }
        let point = usize::try_from((first_frame - self.start_frame) / self.frames_per_point)
            .unwrap_or(self.downmix_minima.len());
        for (channel, &[minimum, maximum]) in extrema.iter().take(self.channels).enumerate() {
            if minimum > maximum {
                continue;
            }
            let index = point * self.channels + channel;
            self.minima[index] = self.minima[index].min(minimum);
            self.maxima[index] = self.maxima[index].max(maximum);
            self.seen[index] = true;
        }
        let mixed = extrema[self.channels];
        self.downmix_minima[point] = self.downmix_minima[point].min(mixed[0]);
        self.downmix_maxima[point] = self.downmix_maxima[point].max(mixed[1]);
    }

    fn finish(self, sample_rate_hz: u32) -> WaveformWindow {
        let downmix_extrema = self
            .downmix_minima
            .iter()
            .zip(&self.downmix_maxima)
            .enumerate()
            .flat_map(|(point, (&minimum, &maximum))| {
                if self.seen[point * self.channels] {
                    [minimum, maximum]
                } else {
                    [0.0, 0.0]
                }
            })
            .collect();
        let mut extrema = Vec::with_capacity(self.minima.len().saturating_mul(2));
        for ((minimum, maximum), seen) in self.minima.into_iter().zip(self.maxima).zip(self.seen) {
            if seen {
                extrema.push(minimum);
                extrema.push(maximum);
            } else {
                extrema.push(0.0);
                extrema.push(0.0);
            }
        }
        let sample_rate = u64::from(sample_rate_hz.max(1));
        WaveformWindow {
            sample_rate_hz,
            channel_count: u16::try_from(self.channels).unwrap_or(u16::MAX),
            start_seconds: frame_seconds(self.start_frame, sample_rate),
            end_seconds: frame_seconds(self.end_frame, sample_rate),
            frames_per_point: u32::try_from(self.frames_per_point).unwrap_or(u32::MAX),
            extrema,
            downmix_extrema,
        }
    }
}

/// Decode a window without cancellation, for tests.
#[cfg(test)]
pub(crate) fn decode_waveform_window(
    path: &Path,
    start_seconds: f64,
    end_seconds: f64,
    max_points: usize,
) -> anyhow::Result<WaveformWindow> {
    decode_waveform_window_cancellable(path, 0, start_seconds, end_seconds, max_points, &|| false)
}

pub(crate) fn decode_waveform_window_cancellable(
    path: &Path,
    audio_track: u32,
    start_seconds: f64,
    end_seconds: f64,
    max_points: usize,
    cancelled: &impl Fn() -> bool,
) -> anyhow::Result<WaveformWindow> {
    anyhow::ensure!(start_seconds.is_finite() && end_seconds.is_finite());
    anyhow::ensure!(start_seconds >= 0.0 && end_seconds > start_seconds);
    anyhow::ensure!(max_points > 0);

    anyhow::ensure!(!cancelled(), "waveform decode cancelled");
    with_session(path, audio_track, cancelled, |session| {
        decode_window(session, start_seconds, end_seconds, max_points, cancelled)
    })
}

fn frame_seconds(frame: u64, sample_rate: u64) -> f64 {
    let sample_rate = sample_rate.max(1);
    let seconds = frame / sample_rate;
    let remainder = frame % sample_rate;
    let nanos = remainder.saturating_mul(1_000_000_000) / sample_rate;
    std::time::Duration::new(seconds, u32::try_from(nanos).unwrap_or(999_999_999)).as_secs_f64()
}

pub(super) fn decode_window(
    session: &WaveformSession,
    start_seconds: f64,
    end_seconds: f64,
    max_points: usize,
    cancelled: &impl Fn() -> bool,
) -> anyhow::Result<WaveformWindow> {
    let sample_rate_hz = session.sample_rate;
    let start_frame = f64_to_u64_saturating(start_seconds * f64::from(sample_rate_hz));
    let end_frame = f64_to_u64_saturating(end_seconds * f64::from(sample_rate_hz))
        .max(start_frame.saturating_add(1));
    let mut accumulator =
        WindowAccumulator::new(start_frame, end_frame, max_points, session.channels);
    let summarized = accumulator.frames_per_point >= SUMMARY_FRAMES
        && accumulator.frames_per_point.is_power_of_two();
    for index in accumulator.start_frame / TILE_FRAMES..end_frame.div_ceil(TILE_FRAMES) {
        if session.reached_eof(index.saturating_mul(TILE_FRAMES)) {
            break;
        }
        let tile = if !summarized {
            let tile = session.tile(index, cancelled)?;
            accumulator.push_pcm(&tile);
            continue;
        } else if session.tile_ends_by(index, end_frame) {
            session.summary(index, accumulator.frames_per_point, cancelled)?
        } else {
            // Summary rows past the end of the window would add samples
            // outside it; such a tile is read as PCM, unless decoding it
            // finds that the file ends within the window.
            let (pcm, summary) =
                session.clipped_tile(index, accumulator.frames_per_point, cancelled)?;
            if !session.tile_ends_by(index, end_frame) {
                accumulator.push_pcm(&pcm);
                continue;
            }
            summary
        };
        let (rows, span) = tile.rows(accumulator.frames_per_point);
        for (row, extrema) in rows.chunks_exact(tile.row_width()).enumerate() {
            accumulator.push_summary(
                index * TILE_FRAMES + super::usize_to_u64(row) * span,
                extrema,
            );
        }
    }
    anyhow::ensure!(!cancelled(), "waveform decode cancelled");
    Ok(accumulator.finish(sample_rate_hz))
}

#[cfg(test)]
pub(super) mod tests {
    use super::*;

    #[cfg(feature = "gst")]
    #[test]
    fn stereo_to_mono_keeps_the_peak_in_both_channels_and_the_mix() {
        let path =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/channel-change.mkv");
        let session = WaveformSession::open(&path).unwrap();
        let tile = session.tile(0, &|| false).unwrap();
        let (stereo, mono) = tile
            .segments
            .split_at(tile.segments.iter().take_while(|p| p.channels == 2).count());
        assert!(!stereo.is_empty() && !mono.is_empty());
        assert!(mono.iter().all(|p| p.channels == 1));
        let (frame, peak) = mono
            .iter()
            .flat_map(|p| (p.first_frame..).zip(p.samples.iter().copied()))
            .max_by(|a, b| a.1.total_cmp(&b.1))
            .unwrap();
        assert!(peak > 0.1);
        println!(
            "{} stereo then {} mono packets, peak {peak} at {frame}",
            stereo.len(),
            mono.len()
        );

        // Cover the whole tile so the coarse window actually reads summaries.
        let peaks = [16_384, 16].map(|points| {
            let window =
                decode_window(&session, 0.0, 16_384.0 / 22_050.0, points, &|| false).unwrap();
            let point = usize::try_from(frame / u64::from(window.frames_per_point)).unwrap();
            let peaks = [
                window.extrema[4 * point + 1],
                window.extrema[4 * point + 3],
                window.downmix_extrema[2 * point + 1],
            ];
            println!("{points} points: {peaks:?}");
            peaks.map(f32::to_bits)
        });
        assert_eq!(peaks, [[peak.to_bits(); 3]; 2]);
    }

    #[test]
    fn meter_windows_preserve_single_sample_peaks_in_every_channel() {
        const CHANNELS: usize = 8;
        let mut samples = vec![0_i16; 96_007 * CHANNELS];
        for channel in 0..CHANNELS {
            let frame = (channel + 1) * 1_237 + 63;
            samples[frame * CHANNELS + channel] =
                -i16::try_from((channel + 1) * 3_000).expect("fixture amplitude fits PCM16");
        }
        let path = write_test_wave(&samples, 48_000, 8);
        // The meter requests two-second windows independently of rendering FPS.
        // Overlapping windows must retain brief, negative-only native-channel peaks.
        for start in [0.0, 0.01] {
            let window = decode_waveform_window(&path, start, 2.0, 2048).expect("meter window");
            assert_eq!(window.channel_count, 8);
            assert!(window.frames_per_point <= 64);
            let mut peaks = [0.0_f32; CHANNELS];
            for point in window.extrema.chunks_exact(CHANNELS * 2) {
                for (channel, pair) in point.chunks_exact(2).enumerate() {
                    peaks[channel] = peaks[channel].max(pair[0].abs()).max(pair[1].abs());
                }
            }
            for (channel, peak) in peaks.iter().enumerate() {
                let expected = f32::from(
                    i16::try_from((channel + 1) * 3_000).expect("fixture amplitude fits PCM16"),
                ) / 32_768.0;
                assert!((peak - expected).abs() < 0.000_001);
            }
        }
        std::fs::remove_file(path).expect("remove meter fixture");
    }

    #[test]
    fn summary_levels_reuse_evicted_pcm_and_preserve_partial_endpoints() {
        let samples: Vec<i16> = (0..131_072)
            .map(|sample| i16::try_from((sample * 73) % 60_000 - 30_000).unwrap())
            .collect();
        let path = write_test_wave(&samples, 48_000, 2);
        let session = WaveformSession::open(&path).expect("open fixture");
        let floats: Vec<_> = samples
            .iter()
            .map(|&sample| f32::from(sample) / 32768.0)
            .collect();
        decode_window(&session, 0.0, 65_536.0 / 48_000.0, 64, &|| false).expect("warm summaries");
        assert_eq!(session.decoded_tiles(), 4);
        session.discard_pcm();
        for points in [64, 128, 256] {
            let window = decode_window(
                &session,
                2_048.0 / 48_000.0,
                65_536.0 / 48_000.0,
                points,
                &|| false,
            )
            .expect("cached resolution");
            let mut expected = WindowAccumulator::new(2_048, 65_536, points, 2);
            expected.push_interleaved(0, &floats, 2);
            let expected = expected.finish(48_000);
            assert_eq!(window.extrema, expected.extrema);
            assert_eq!(window.downmix_extrema, expected.downmix_extrema);
            assert_eq!(
                session.decoded_tiles(),
                4,
                "summary zoom must not reopen PCM"
            );
        }
        let window = decode_window(
            &session,
            2_048.0 / 48_000.0,
            65_519.0 / 48_000.0,
            64,
            &|| false,
        )
        .expect("partial final bin");
        let mut expected = WindowAccumulator::new(2_048, 65_519, 64, 2);
        expected.push_interleaved(0, &floats, 2);
        assert_eq!(window.extrema, expected.finish(48_000).extrema);
        assert_eq!(
            session.decoded_tiles(),
            5,
            "only the clipped endpoint needs PCM"
        );
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[test]
    fn surround_whole_track_windows_after_zoomed_ones_do_not_decode_again() {
        // Twenty tiles and part of another.
        assert_whole_track_windows_after_zoomed_ones_do_not_decode(20 * 16_384 + 4_321);
    }

    #[test]
    fn whole_track_windows_of_a_file_ending_on_a_tile_edge_do_not_decode_again() {
        // Its last packet ends where its last tile does.
        assert_whole_track_windows_after_zoomed_ones_do_not_decode(20 * 16_384);
    }

    fn assert_whole_track_windows_after_zoomed_ones_do_not_decode(frames: u32) {
        const CHANNELS: usize = 6;
        const RATE: u32 = 96_000;
        let mut samples: Vec<i16> = (0..i64::from(frames) * 6)
            .map(|sample| i16::try_from((sample * 7_919) % 50_000 - 25_000).unwrap())
            .collect();
        // Single-sample peaks on both sides of a tile edge.
        samples[(7 * 16_384 - 1) * CHANNELS + 2] = i16::MIN;
        samples[7 * 16_384 * CHANNELS + 4] = i16::MAX;
        let path = write_test_wave(&samples, RATE, 6);
        let floats: Vec<_> = samples
            .iter()
            .map(|&sample| f32::from(sample) / 32768.0)
            .collect();
        let session = WaveformSession::open(&path).expect("open fixture");
        // The fine caches hold a few tiles, as the real ones hold seconds of
        // a hi-res surround track.
        session.limit_fine_caches(3 * 16_384 * CHANNELS * 4 + 4_096, 60_000);
        let duration = f64::from(frames) / f64::from(RATE);
        let whole_track = |end_seconds: f64| {
            let window =
                decode_window(&session, 0.0, end_seconds, 300, &|| false).expect("whole track");
            let end_frame = f64_to_u64_saturating(end_seconds * f64::from(RATE));
            let mut expected = WindowAccumulator::new(0, end_frame, 300, CHANNELS);
            expected.push_interleaved(0, &floats, CHANNELS);
            let expected = expected.finish(RATE);
            assert!(window.frames_per_point >= 1_024);
            assert_eq!(window.extrema, expected.extrema);
            assert_eq!(window.downmix_extrema, expected.downmix_extrema);
        };
        whole_track(duration);
        let tiles = usize::try_from(frames.div_ceil(16_384)).unwrap();
        assert_eq!(session.decoded_tiles(), tiles);

        // Zoomed windows read PCM and fine summaries, and cycle both caches.
        for (start, end, points) in [(0.5, 1.0, 3_440), (1.5, 3.0, 300), (0.1, 0.4, 3_440)] {
            decode_window(&session, start, end, points, &|| false).expect("zoomed window");
        }
        let decoded = session.decoded_tiles();
        assert!(decoded > tiles, "the zoomed windows decoded");

        // Also a window ending short of the file, which reads its last tile
        // as PCM.
        for end_seconds in [duration, duration - 0.001] {
            whole_track(end_seconds);
        }
        assert_eq!(
            session.decoded_tiles(),
            decoded,
            "a whole-track window decoded again"
        );
        let (bytes, budget) = session.coarse_summary_bytes();
        assert!(bytes > 0 && bytes <= budget);
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[test]
    fn coarse_windows_beyond_a_full_store_reuse_cached_fine_summaries() {
        // One tile a second, so that windows on whole seconds are on tile
        // edges.
        const RATE: u32 = 16_384;
        let samples: Vec<i16> = (0..i64::from(12 * 16_384 + 100) * 2)
            .map(|sample| i16::try_from((sample * 7_919) % 50_000 - 25_000).unwrap())
            .collect();
        let path = write_test_wave(&samples, RATE, 2);
        let floats: Vec<_> = samples
            .iter()
            .map(|&sample| f32::from(sample) / 32768.0)
            .collect();
        let session = WaveformSession::open(&path).expect("open fixture");
        // The store is full, as for the later minutes of a long recording;
        // the fine summaries fit, and their PCM does not.
        session.limit_coarse_summaries(0);
        session.limit_fine_caches(0, 16 * 1024 * 1024);
        let fine = decode_window(&session, 2.0, 10.0, 256, &|| false).expect("fine window");
        assert_eq!(fine.frames_per_point, 512);
        assert_eq!(session.decoded_tiles(), 8);
        for _ in 0..2 {
            let window = decode_window(&session, 2.0, 10.0, 64, &|| false).expect("coarse window");
            assert_eq!(window.frames_per_point, 2_048);
            let mut expected = WindowAccumulator::new(2 * 16_384, 10 * 16_384, 64, 2);
            expected.push_interleaved(0, &floats, 2);
            let expected = expected.finish(RATE);
            assert_eq!(window.extrema, expected.extrema);
            assert_eq!(window.downmix_extrema, expected.downmix_extrema);
        }
        assert_eq!(session.decoded_tiles(), 8, "coarse windows decoded again");
        assert_eq!(session.coarse_summary_bytes().0, 0);
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[test]
    fn overlapping_cached_views_match_direct_aggregation_at_every_resolution() {
        let samples: Vec<i16> = (0..100_006)
            .map(|sample| i16::try_from((sample * 73) % 60_000 - 30_000).unwrap())
            .collect();
        let path = write_test_wave(&samples, 48_000, 2);
        let session = WaveformSession::open(&path).expect("open fixture");
        let floats: Vec<_> = samples
            .iter()
            .map(|&sample| f32::from(sample) / 32768.0)
            .collect();
        for (start, end) in [(1_001, 40_013), (2_003, 39_001), (1_001, 40_013)] {
            for points in [1, 31, 1_000, 65_536] {
                let actual = decode_window(
                    &session,
                    f64::from(start) / 48_000.0,
                    f64::from(end) / 48_000.0,
                    points,
                    &|| false,
                )
                .expect("cached view");
                let mut expected = WindowAccumulator::new(start as u64, end as u64, points, 2);
                expected.push_interleaved(0, &floats, 2);
                let expected = expected.finish(48_000);
                assert_eq!(actual.extrema, expected.extrema);
                assert_eq!(actual.downmix_extrema, expected.downmix_extrema);
            }
        }
        // The windows of summaries keep the summaries of the tiles they
        // read, and of the tile their end clips, not their PCM: the first
        // pass decodes tiles 0 to 2 for them, and tile 2 once more after
        // the others were decoded, then the window at sample resolution its
        // three tiles, which it keeps. The passes after it decode nothing.
        assert_eq!(
            session.decoded_tiles(),
            3 + 1 + 3,
            "all overlapping resolutions reuse what they cached"
        );
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[test]
    fn shared_service_invalidates_replaced_file_and_track_identity() {
        let first = write_test_wave(&vec![8_192; 1_003], 1_000, 1);
        let second = write_test_wave(&vec![-16_384; 2_003], 1_000, 1);
        let read = |path: &Path| {
            decode_waveform_window(path, 0.0, 0.5, 100)
                .expect("decode")
                .extrema
        };
        assert!(read(&first).iter().all(|&value| value == 0.25));
        assert!(read(&second).iter().all(|&value| value == -0.5));
        assert!(read(&first).iter().all(|&value| value == 0.25));
        std::fs::copy(&second, &first).expect("replace active source");
        assert!(read(&first).iter().all(|&value| value == -0.5));
        std::fs::remove_file(first).expect("remove fixture");
        std::fs::remove_file(second).expect("remove fixture");
    }

    #[test]
    fn waveform_downmix_cancels_opposite_channels_before_peak_aggregation() {
        let samples = [16_384, -16_384, -8_192, 8_192, 24_576, -24_576];
        let path = write_test_wave(&samples, 3, 2);
        for points in [1, 3] {
            let window = decode_waveform_window(&path, 0.0, 1.0, points).expect("decode mix");
            assert!(window
                .downmix_extrema
                .iter()
                .all(|value| value.abs() < f32::EPSILON));
            assert!(window.extrema.iter().any(|value| value.abs() > 0.49));
        }
        std::fs::remove_file(path).expect("remove fixture");
    }

    #[test]
    fn waveform_downmix_preserves_in_phase_signal_amplitude() {
        let mut accumulator = WindowAccumulator::new(0, 2, 1, 2);
        accumulator.push_interleaved(0, &[0.75, 0.75, -0.25, -0.25], 2);
        assert_eq!(accumulator.finish(48_000).downmix_extrema, [-0.25, 0.75]);
    }

    #[test]
    fn compressed_seek_window_matches_the_absolute_sample_grid() {
        // Synthesized 440 Hz mono tone, 48 kHz, encoded with ffmpeg/libmp3lame.
        // Embedded so the test needs neither an encoder nor external media.
        let path =
            std::env::temp_dir().join(format!("ferrous-seek-tone-{}.mp3", std::process::id()));
        std::fs::write(&path, include_bytes!("fixtures/seek-tone.mp3")).expect("write fixture");
        let full = decode_waveform_window(&path, 0.0, 1.0, 48_000).expect("full decode");
        let window = decode_waveform_window(&path, 0.731, 0.751, 960).expect("seek decode");
        std::fs::remove_file(path).expect("remove fixture");
        assert_eq!(window.frames_per_point, 1);
        assert_eq!(window.sample_rate_hz, 48_000);
        let offset = 35_088 * 2;
        for (actual, expected) in window.extrema.iter().zip(&full.extrema[offset..]) {
            assert!(
                (actual - expected).abs() < 0.005,
                "seek changed sample phase: {actual} vs {expected}"
            );
        }
    }

    #[test]
    fn exact_window_seek_preserves_non_packet_aligned_pcm_samples() {
        let samples: Vec<i16> = (0..10_003)
            .map(|frame| (frame % 1000) as i16 * 20)
            .collect();
        let path = write_test_wave(&samples, 1000, 1);
        for frame in [1, 239, 1234, 7001] {
            let window = decode_waveform_window(
                &path,
                f64::from(frame) / 1000.0,
                f64::from(frame + 10) / 1000.0,
                16,
            )
            .expect("exact window");
            assert_eq!(window.frames_per_point, 1);
            assert!(
                (window.extrema[0] - f32::from(samples[frame as usize]) / 32768.0).abs() < 0.0001
            );
        }
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// A WAV fixture in the temp directory, at a path no other call in this
    /// process shares, so tests running in parallel never remove each
    /// other's files.
    pub(crate) fn write_test_wave(
        samples: &[i16],
        sample_rate: u32,
        channels: u16,
    ) -> std::path::PathBuf {
        static NEXT_FIXTURE: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let fixture = NEXT_FIXTURE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let mut path = std::env::temp_dir();
        path.push(format!(
            "ferrous-waveform-window-{}-{fixture}.wav",
            std::process::id()
        ));
        write_test_wave_to(&path, samples, sample_rate, channels);
        path
    }

    #[test]
    fn fixtures_of_the_same_length_get_their_own_files() {
        let first = write_test_wave(&[1_000; 64], 1_000, 1);
        let second = write_test_wave(&[-1_000; 64], 1_000, 1);
        assert_ne!(first, second);
        std::fs::remove_file(&first).expect("remove first fixture");
        assert!(
            second.exists(),
            "removing one fixture left the other in place"
        );
        std::fs::remove_file(&second).expect("remove second fixture");
    }

    /// A 16-bit PCM WAV file of `samples` at `path`.
    pub(crate) fn write_test_wave_to(
        path: &Path,
        samples: &[i16],
        sample_rate: u32,
        channels: u16,
    ) {
        // The whole file in one buffer and one write: a write per sample
        // costs a system call each, which made the fixtures of the longer
        // tests take most of their time.
        let data_bytes = u32::try_from(samples.len().saturating_mul(2)).unwrap();
        let mut bytes = Vec::with_capacity(44 + samples.len() * 2);
        bytes.extend_from_slice(b"RIFF");
        bytes.extend_from_slice(&(36 + data_bytes).to_le_bytes());
        bytes.extend_from_slice(b"WAVEfmt ");
        bytes.extend_from_slice(&16_u32.to_le_bytes());
        bytes.extend_from_slice(&1_u16.to_le_bytes());
        bytes.extend_from_slice(&channels.to_le_bytes());
        bytes.extend_from_slice(&sample_rate.to_le_bytes());
        let byte_rate = sample_rate * u32::from(channels) * 2;
        bytes.extend_from_slice(&byte_rate.to_le_bytes());
        bytes.extend_from_slice(&(channels * 2).to_le_bytes());
        bytes.extend_from_slice(&16_u16.to_le_bytes());
        bytes.extend_from_slice(b"data");
        bytes.extend_from_slice(&data_bytes.to_le_bytes());
        for sample in samples {
            bytes.extend_from_slice(&sample.to_le_bytes());
        }
        std::fs::write(path, bytes).unwrap();
    }

    #[test]
    fn an_mp3_detail_window_shows_its_click_at_its_playback_time() {
        // A click at 0.2 s (frame 8,820) once the encoder delay is cut, as
        // playback cuts it; see `fixtures/README.md`.
        let path = std::env::temp_dir().join(format!(
            "ferrous-waveform-window-gapless-click-{}.mp3",
            std::process::id()
        ));
        std::fs::write(&path, include_bytes!("fixtures/gapless-click.mp3")).expect("fixture");
        let window = decode_waveform_window(&path, 0.15, 0.25, 4_410).expect("window");
        std::fs::remove_file(path).expect("remove fixture");

        assert_eq!(window.frames_per_point, 1);
        let loudest = window
            .extrema
            .chunks_exact(2)
            .enumerate()
            .max_by(|(_, a), (_, b)| {
                a[1].abs()
                    .max(a[0].abs())
                    .total_cmp(&b[1].abs().max(b[0].abs()))
            })
            .map(|(point, _)| point)
            .expect("points");
        let frame =
            (window.start_seconds * 44_100.0).round() + f64::from(u32::try_from(loudest).unwrap());
        assert!(
            (frame - 8_820.0).abs() <= 4.0,
            "the click is at frame {frame}"
        );
    }

    #[test]
    fn cancelled_window_does_not_open_the_source() {
        let error = decode_waveform_window_cancellable(
            Path::new("/missing/cancelled.wav"),
            0,
            0.0,
            1.0,
            100,
            &|| true,
        )
        .expect_err("cancel before opening");
        assert!(error.to_string().contains("cancelled"));
    }

    #[test]
    fn window_decode_observes_cancellation_between_packets() {
        let path = write_test_wave(&vec![100; 48_003], 48_000, 1);
        let checks = std::cell::Cell::new(0);
        let result = decode_waveform_window_cancellable(&path, 0, 0.0, 1.0, 100, &|| {
            checks.set(checks.get() + 1);
            checks.get() > 2
        });
        std::fs::remove_file(path).expect("remove fixture");
        assert!(result
            .expect_err("cancel during decode")
            .to_string()
            .contains("cancelled"));
        assert_eq!(checks.get(), 3);
    }

    #[test]
    fn window_decoder_preserves_signed_samples_at_sample_resolution() {
        let samples = [-16_384, 8_192, 16_384, -8_192];
        let path = write_test_wave(&samples, 4, 1);
        let window = decode_waveform_window(&path, 0.0, 1.0, 4).unwrap();
        let _ = std::fs::remove_file(path);

        assert_eq!(window.sample_rate_hz, 4);
        assert_eq!(window.channel_count, 1);
        assert_eq!(window.frames_per_point, 1);
        assert_eq!(window.extrema.len(), 8);
        assert!((window.extrema[0] + 0.5).abs() < 0.001);
        assert!((window.extrema[2] - 0.25).abs() < 0.001);
    }

    #[test]
    fn window_decoder_peak_holds_minimum_and_maximum_per_channel() {
        let samples = [
            -16_384, 4_096, 8_192, -12_288, 16_384, -4_096, -8_192, 12_288,
        ];
        let path = write_test_wave(&samples, 4, 2);
        let window = decode_waveform_window(&path, 0.0, 1.0, 2).unwrap();
        let _ = std::fs::remove_file(path);

        assert_eq!(window.channel_count, 2);
        assert_eq!(window.frames_per_point, 2);
        assert_eq!(window.extrema.len(), 8);
        assert!((window.extrema[0] + 0.5).abs() < 0.001);
        assert!((window.extrema[1] - 0.25).abs() < 0.001);
        assert!((window.extrema[2] + 0.375).abs() < 0.001);
        assert!((window.extrema[3] - 0.125).abs() < 0.001);
    }

    #[test]
    fn overlapping_windows_keep_shared_bins_sample_aligned() {
        let samples = (0_i16..300_i16)
            .map(|sample| sample.saturating_mul(100).saturating_sub(15_000))
            .collect::<Vec<_>>();
        let path = write_test_wave(&samples, 100, 1);
        let first = decode_waveform_window(&path, 0.03, 2.03, 50).unwrap();
        let second = decode_waveform_window(&path, 0.07, 2.07, 50).unwrap();
        let _ = std::fs::remove_file(path);

        assert_eq!(first.frames_per_point, 4);
        assert_eq!(second.frames_per_point, 4);
        assert!((first.start_seconds - 0.04).abs() < 0.000_001);
        assert!((second.start_seconds - 0.08).abs() < 0.000_001);
        assert_eq!(first.extrema[2..98], second.extrema[0..96]);
    }
}
