// SPDX-License-Identifier: GPL-3.0-or-later

use std::time::{Duration, Instant};

use realfft::{num_complex::Complex32, RealFftPlanner, RealToComplex};
use symphonia::core::audio::{SampleBuffer, SignalSpec};

use super::{seconds_from_frames, small_usize_to_f32, usize_to_u64};

#[derive(Clone)]
pub(super) struct StftComputer {
    r2c: std::sync::Arc<dyn RealToComplex<f32>>,
    fft_in: Vec<f32>,
    fft_out: Vec<Complex32>,
    scratch: Vec<Complex32>,
    row: Vec<f32>,
    pending_skip: usize,
    pending: Vec<f32>,
    pending_start: usize,
    window: Vec<f32>,
    fft_size: usize,
    hop_size: usize,
}

impl StftComputer {
    pub(super) fn new(fft_size: usize, hop_size: usize) -> Self {
        let mut planner = RealFftPlanner::<f32>::new();
        let r2c = planner.plan_fft_forward(fft_size);
        let fft_in = r2c.make_input_vec();
        let fft_out = r2c.make_output_vec();
        let scratch = r2c.make_scratch_vec();
        let row = vec![0.0; fft_out.len()];
        // Blackman-Harris (as in DeaDBeeF spectrogram) gives cleaner bin separation.
        let window = blackman_harris_window(fft_size);

        Self {
            r2c,
            fft_in,
            fft_out,
            scratch,
            row,
            pending_skip: 0,
            pending: Vec::with_capacity(fft_size * 2),
            pending_start: 0,
            window,
            fft_size,
            hop_size: hop_size.max(1),
        }
    }

    pub(super) fn reset(&mut self) {
        self.pending.clear();
        self.pending_start = 0;
        self.pending_skip = 0;
    }

    #[cfg(test)]
    pub(super) fn enqueue_samples(&mut self, samples: &[f32]) {
        self.enqueue_with(samples.len(), |pending, first| {
            pending.extend_from_slice(&samples[first..]);
        });
    }

    /// Queue `samples` samples that `fill` appends to the queue from the
    /// given one on, so that a batch is copied once, straight into the queue.
    pub(super) fn enqueue_with(&mut self, samples: usize, fill: impl FnOnce(&mut Vec<f32>, usize)) {
        self.compact_pending_if_needed();
        let skip = self.pending_skip.min(samples);
        self.pending_skip -= skip;
        // Decode workers drain each packet before reading the next. Never drop
        // queued audio: packet size must not change the absolute FFT grid.
        let queued = self.pending.len();
        fill(&mut self.pending, skip);
        debug_assert_eq!(self.pending.len() - queued, samples - skip);
    }

    pub(super) fn has_row(&self) -> bool {
        self.pending_available() >= self.fft_size
    }

    /// How many rows [`Self::take_row`] gives before it needs more audio.
    pub(super) fn available_rows(&self) -> usize {
        // Each row but the last advances by a whole hop.
        self.pending_available()
            .checked_sub(self.fft_size)
            .map_or(0, |beyond| beyond / self.hop_size + 1)
    }

    pub(super) fn take_row(&mut self) -> Option<&[f32]> {
        self.take_complex()?;
        for (power, bin) in self.row.iter_mut().zip(&self.fft_out) {
            *power = bin.norm_sqr();
        }
        Some(&self.row)
    }

    pub(super) fn take_complex(&mut self) -> Option<&[Complex32]> {
        if !self.has_row() {
            return None;
        }
        for i in 0..self.fft_size {
            self.fft_in[i] = self.pending[self.pending_start + i] * self.window[i];
        }
        self.r2c
            .process_with_scratch(&mut self.fft_in, &mut self.fft_out, &mut self.scratch)
            .expect("FFT buffers match the plan that allocated them");
        let advance = self.hop_size.min(self.pending_available());
        self.pending_start += advance;
        // A hop wider than the FFT can cross packet boundaries. Carry that
        // gap into subsequent enqueues instead of shortening the hop.
        self.pending_skip = self.hop_size - advance;
        self.compact_pending_if_needed();
        Some(&self.fft_out)
    }

    #[cfg(test)]
    pub(super) fn take_rows(&mut self, max_rows: usize) -> Vec<Vec<f32>> {
        (0..max_rows)
            .map_while(|_| self.take_row().map(<[f32]>::to_vec))
            .collect()
    }

    /// The queued samples the next window starts at.
    #[cfg(test)]
    pub(super) fn pending_samples(&self) -> &[f32] {
        &self.pending[self.pending_start..]
    }

    pub(super) fn pending_len(&self) -> usize {
        self.pending_available()
    }

    pub(super) fn fft_size(&self) -> usize {
        self.fft_size
    }

    #[allow(dead_code)]
    pub(super) fn hop_size(&self) -> usize {
        self.hop_size
    }

    fn pending_available(&self) -> usize {
        self.pending.len().saturating_sub(self.pending_start)
    }

    fn compact_pending_if_needed(&mut self) {
        if self.pending_start == 0 {
            return;
        }
        let should_compact = self.pending_start >= self.fft_size * 8
            || self.pending_start >= self.pending.len().saturating_div(2);
        if should_compact {
            self.pending.drain(0..self.pending_start);
            self.pending_start = 0;
        }
    }
}

#[derive(Clone)]
pub(super) struct PeakHoldResampler {
    output_interval: f64,
    accumulator: f64,
    peak: Vec<f32>,
    output: Vec<f32>,
    /// Whether [`Self::flush`] sent the open interval as a column.
    flushed: bool,
}

impl PeakHoldResampler {
    pub(super) fn new(output_interval: f64) -> Self {
        Self {
            output_interval: output_interval.max(1.0),
            accumulator: 0.0,
            peak: Vec::new(),
            output: Vec::new(),
            flushed: false,
        }
    }

    pub(super) fn output_interval(&self) -> f64 {
        self.output_interval
    }

    pub(super) fn reset_at_column(&mut self, column: u64, input_hop: usize, output_hop: usize) {
        let offset =
            column.saturating_mul(usize_to_u64(output_hop)) % usize_to_u64(input_hop.max(1));
        // Hop sizes are bounded to the supported FFT/zoom range.
        #[allow(clippy::cast_precision_loss)]
        {
            self.accumulator = -(offset as f64) / input_hop.max(1) as f64;
        }
        self.peak.fill(f32::NEG_INFINITY);
        self.flushed = false;
    }

    pub(super) fn push(&mut self, row: &[f32]) -> Option<&[f32]> {
        self.push_with(row, |peak, values| {
            for (p, &v) in peak.iter_mut().zip(values) {
                *p = p.max(v);
            }
        })
    }

    pub(super) fn push_with(
        &mut self,
        row: &[f32],
        merge: impl FnOnce(&mut [f32], &[f32]),
    ) -> Option<&[f32]> {
        if self.peak.len() != row.len() {
            self.peak = vec![f32::NEG_INFINITY; row.len()];
        }

        merge(&mut self.peak, row);
        self.accumulator += 1.0;

        if self.accumulator >= self.output_interval {
            self.accumulator -= self.output_interval;
            // A flushed interval was sent as a column already.
            let sent = std::mem::take(&mut self.flushed);
            if !sent {
                self.output.clone_from(&self.peak);
            }
            // The boundary row contributes to the NEXT interval too
            // (peak-hold is idempotent — including a value twice is safe).
            if self.accumulator > 0.0 {
                self.peak.copy_from_slice(row);
            } else {
                self.peak.fill(f32::NEG_INFINITY);
            }
            (!sent).then_some(&self.output)
        } else {
            None
        }
    }

    /// The rows of the open interval as a column, at the end of the audio,
    /// once. The interval stays open: the rows of a gapless continuation's
    /// next file complete it, and the next column after it starts where the
    /// interval grid puts it. The column they complete is not emitted again,
    /// as the one sent here holds its place.
    pub(super) fn flush(&mut self) -> Option<&[f32]> {
        if !self.flushed
            && self.accumulator > 0.0
            && !self.peak.is_empty()
            && self.peak.iter().any(|&v| v > f32::NEG_INFINITY)
        {
            self.flushed = true;
            self.output.clone_from(&self.peak);
            Some(&self.output)
        } else {
            None
        }
    }
}

pub(super) fn blackman_harris_window(size: usize) -> Vec<f32> {
    let n = small_usize_to_f32(size);
    (0..size)
        .map(|i| {
            let phase = (2.0 * std::f32::consts::PI * small_usize_to_f32(i)) / n;
            0.35875 - 0.48829 * phase.cos() + 0.14128 * (2.0 * phase).cos()
                - 0.01168 * (3.0 * phase).cos()
        })
        .collect()
}

/// How far an overview waveform update reaches.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum OverviewProgress {
    /// A preview while the decode goes on.
    Partial,
    /// The decode stopped at an error before the end of the file. The peaks
    /// cover only the audio before it, and are not saved.
    Truncated,
    /// The decode reached the end of the file, but the file ends before the
    /// length its header gives: it was cut off. The peaks cover the audio
    /// up to the cut, which playback also stops at, and are not saved, so
    /// every play of the file finds the cut again.
    EndsEarly(CutOff),
    /// The decode reached the end of the file.
    Complete,
}

/// Where a file cut off before the length its header gives ends.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) struct CutOff {
    /// What the file's frames are called, such as `FLAC`; `None` for PCM,
    /// which has none.
    pub(super) frames: Option<&'static str>,
    /// The frame after the last one the decode reached, on the file's
    /// timeline: a damaged packet before it does not move it.
    pub(super) end_frame: u64,
    pub(super) sample_rate_hz: u64,
}

impl CutOff {
    /// Where playback stops, in seconds.
    pub(super) fn seconds(&self) -> f32 {
        seconds_from_frames(self.end_frame, self.sample_rate_hz)
    }
}

/// The fewest peaks an overview preview has: the analysis thread shows
/// previews from this many on.
pub(super) const MIN_PREVIEW_PEAKS: usize = 24;

/// The least time between two overview previews after the first.
const PREVIEW_INTERVAL: Duration = Duration::from_millis(240);

/// When an overview decode sends its next preview: the first as soon as it
/// has enough peaks to show, later ones once [`PREVIEW_INTERVAL`] has passed
/// since the last.
#[derive(Debug, Default)]
pub(super) struct PreviewThrottle {
    last_sent: Option<Instant>,
}

impl PreviewThrottle {
    pub(super) fn is_due(&self, now: Instant) -> bool {
        self.last_sent
            .is_none_or(|last| now.saturating_duration_since(last) >= PREVIEW_INTERVAL)
    }

    pub(super) fn sent(&mut self, now: Instant) {
        self.last_sent = Some(now);
    }
}

pub(super) struct WaveformAccumulator {
    peaks: Vec<f32>,
    bucket_peak: f32,
    bucket_count: u64,
    covered_frames: u64,
    block_size: u64,
    max_points: usize,
    sample_rate_hz: u64,
    preview: PreviewThrottle,
}

impl WaveformAccumulator {
    pub(super) fn new(max_points: usize, estimated_frames: u64, sample_rate_hz: u64) -> Self {
        Self {
            peaks: Vec::with_capacity(max_points),
            bucket_peak: 0.0,
            bucket_count: 0,
            covered_frames: 0,
            block_size: (estimated_frames / usize_to_u64(max_points.max(1))).max(1),
            max_points,
            sample_rate_hz,
            preview: PreviewThrottle::default(),
        }
    }

    /// Push the frames of `samples`, interleaved in `channels` channels, each
    /// as the peak of its loudest channel. Returns `false` once `on_update`
    /// or `is_cancelled` ends the decode.
    pub(super) fn push_frames<F, C>(
        &mut self,
        samples: &[f32],
        channels: usize,
        on_update: &mut F,
        is_cancelled: &mut C,
    ) -> bool
    where
        F: FnMut(Vec<f32>, f32, OverviewProgress) -> bool,
        C: FnMut() -> bool,
    {
        let channels = channels.max(1);
        let mut rest = samples;
        while !rest.is_empty() {
            if is_cancelled() {
                return false;
            }
            // The loudest channel of the loudest frame is just the largest
            // magnitude in the interleaved slice. Stop at bucket boundaries
            // (which may move on a fold), and keep cancellation responsive.
            let room = usize::try_from(self.block_size - self.bucket_count).unwrap_or(usize::MAX);
            let frames = room.min(4096).min(rest.len().div_ceil(channels));
            let (block, tail) = rest.split_at(frames.saturating_mul(channels).min(rest.len()));
            let peak = peak_magnitude(block);
            if !self.push_block_at(peak, usize_to_u64(frames), Instant::now, on_update) {
                return false;
            }
            rest = tail;
        }
        true
    }

    fn push_block_at<F, N>(&mut self, amp: f32, frames: u64, now: N, on_update: &mut F) -> bool
    where
        F: FnMut(Vec<f32>, f32, OverviewProgress) -> bool,
        N: FnOnce() -> Instant,
    {
        if amp > self.bucket_peak {
            self.bucket_peak = amp;
        }
        self.bucket_count = self.bucket_count.saturating_add(frames);
        self.covered_frames = self.covered_frames.saturating_add(frames);

        if self.bucket_count < self.block_size {
            return true;
        }

        self.peaks.push(self.bucket_peak.clamp(0.0, 1.0));
        self.bucket_peak = 0.0;
        self.bucket_count = 0;
        while self.peaks.len() > self.max_points {
            self.peaks = fold_waveform_peaks(&self.peaks);
            self.block_size = self.block_size.saturating_mul(2).max(1);
        }
        if self.peaks.len() < MIN_PREVIEW_PEAKS {
            return true;
        }
        let now = now();
        if !self.preview.is_due(now) {
            return true;
        }

        self.preview.sent(now);
        on_update(
            self.peaks.clone(),
            self.coverage_seconds(),
            OverviewProgress::Partial,
        )
    }

    /// The seconds of audio pushed so far.
    pub(super) fn coverage_seconds(&self) -> f32 {
        seconds_from_frames(self.covered_frames, self.sample_rate_hz)
    }

    pub(super) fn finish(mut self) -> Vec<f32> {
        if self.bucket_count > 0 {
            self.peaks.push(self.bucket_peak.clamp(0.0, 1.0));
        }
        reduce_waveform_peaks(&self.peaks, self.max_points)
    }
}

pub(super) fn ensure_sample_buffer(
    sample_buf: &mut Option<SampleBuffer<f32>>,
    capacity: usize,
    spec: SignalSpec,
) -> &mut SampleBuffer<f32> {
    let capacity_u64 = usize_to_u64(capacity);
    if sample_buf
        .as_ref()
        .is_none_or(|buffer| buffer.capacity() < capacity)
    {
        *sample_buf = Some(SampleBuffer::<f32>::new(capacity_u64, spec));
    }

    sample_buf
        .as_mut()
        .expect("sample buffer is initialized above")
}

/// Positive IEEE floats sort by their bits. An integer maximum lets the
/// compiler vectorize the reduction while ignoring NaNs as `f32::max` does.
fn peak_magnitude(samples: &[f32]) -> f32 {
    let peak = samples
        .iter()
        .map(|sample| {
            if sample.is_nan() {
                0
            } else {
                sample.abs().to_bits()
            }
        })
        .max()
        .unwrap_or(0);
    f32::from_bits(peak)
}

pub(super) fn fold_waveform_peaks(peaks: &[f32]) -> Vec<f32> {
    let mut reduced = Vec::with_capacity(peaks.len().div_ceil(2));
    for chunk in peaks.chunks(2) {
        let mut peak = 0.0f32;
        for &value in chunk {
            if value > peak {
                peak = value;
            }
        }
        reduced.push(peak);
    }
    reduced
}

pub(super) fn reduce_waveform_peaks(peaks: &[f32], max_points: usize) -> Vec<f32> {
    if peaks.len() <= max_points || max_points == 0 {
        return peaks.to_vec();
    }

    let mut reduced = Vec::with_capacity(max_points);
    for i in 0..max_points {
        let start = i.saturating_mul(peaks.len()) / max_points;
        let end = (i + 1).saturating_mul(peaks.len()) / max_points;
        reduced.push(peaks[start..end].iter().copied().fold(0.0_f32, f32::max));
    }
    reduced
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn available_rows_counts_the_rows_take_row_gives() {
        for (fft_size, hop_size) in [(512, 128), (512, 512), (256, 1_000)] {
            let mut stft = StftComputer::new(fft_size, hop_size);
            for packet in [100, 700, 3_000, 37, 5_000] {
                stft.enqueue_samples(&vec![0.5; packet]);
                let available = stft.available_rows();
                let mut taken = 0;
                while stft.take_row().is_some() {
                    taken += 1;
                }
                assert_eq!(available, taken, "FFT {fft_size}, hop {hop_size}");
                assert_eq!(stft.available_rows(), 0);
            }
        }
    }

    /// The previews of `frames` frames pushed into `waveform` at `at`: their
    /// lengths, the seconds they cover and their progress.
    fn push_at(
        waveform: &mut WaveformAccumulator,
        frames: usize,
        at: Instant,
    ) -> Vec<(usize, f32, OverviewProgress)> {
        let mut updates = Vec::new();
        for _ in 0..frames {
            let mut on_update = |peaks: Vec<f32>, coverage, progress| {
                updates.push((peaks.len(), coverage, progress));
                true
            };
            assert!(waveform.push_block_at(0.5, 1, || at, &mut on_update));
        }
        updates
    }

    #[test]
    fn the_first_overview_preview_does_not_wait_for_the_interval() {
        // A peak every 10 frames of a 1 kHz stream.
        let mut waveform = WaveformAccumulator::new(1_024, 10_240, 1_000);
        let start = Instant::now();

        assert!(push_at(&mut waveform, MIN_PREVIEW_PEAKS * 10 - 1, start).is_empty());
        // The first preview goes as soon as it has enough peaks, at the time
        // the decode started, and is not complete.
        let [(peaks, coverage, progress)] =
            <[_; 1]>::try_from(push_at(&mut waveform, 1, start)).expect("one preview");
        assert_eq!(peaks, MIN_PREVIEW_PEAKS);
        assert!((coverage - 0.24).abs() < 1e-6, "covers {coverage} s");
        assert_eq!(progress, OverviewProgress::Partial);

        // Later ones wait for the interval.
        let interval = Duration::from_millis(240);
        let almost = start + interval - Duration::from_millis(1);
        assert!(push_at(&mut waveform, 100, almost).is_empty());
        let [(peaks, coverage, progress)] =
            <[_; 1]>::try_from(push_at(&mut waveform, 10, start + interval)).expect("one preview");
        assert_eq!(peaks, MIN_PREVIEW_PEAKS + 11);
        assert!((coverage - 0.35).abs() < 1e-6, "covers {coverage} s");
        assert_eq!(progress, OverviewProgress::Partial);
        assert!(push_at(&mut waveform, 100, almost + interval).is_empty());
        assert_eq!(push_at(&mut waveform, 10, start + interval * 2).len(), 1);
    }

    #[test]
    fn waveform_reduction_preserves_peaks_between_bins_and_at_tail() {
        assert_eq!(
            reduce_waveform_peaks(&[0.0, 0.9, 0.0, 0.0, 0.7], 2),
            [0.9, 0.7]
        );
        for index in 0..33 {
            let mut peaks = vec![0.0; 33];
            peaks[index] = 1.0;
            let reduced = reduce_waveform_peaks(&peaks, 8);
            assert_eq!(reduced.len(), 8);
            assert_eq!(reduced.iter().copied().fold(0.0_f32, f32::max), 1.0);
        }
    }

    #[test]
    fn stft_matches_absolute_windows_for_large_packets_and_wide_hops() {
        let samples: Vec<f32> = (0u16..32_768)
            .map(|i| (f32::from(i) * 0.031).sin())
            .collect();
        for hop in [128, 512, 2_048] {
            let expected: Vec<Vec<f32>> = (0..=samples.len() - 512)
                .step_by(hop)
                .map(|start| {
                    let mut oracle = StftComputer::new(512, hop);
                    oracle.enqueue_samples(&samples[start..start + 512]);
                    oracle.take_row().unwrap().to_vec()
                })
                .collect();
            for packet_size in [1, 7, 511, 513, 4_096, 32_768] {
                let mut stft = StftComputer::new(512, hop);
                let mut actual = Vec::new();
                for packet in samples.chunks(packet_size) {
                    stft.enqueue_samples(packet);
                    while let Some(row) = stft.take_row() {
                        actual.push(row.to_vec());
                    }
                }
                assert_eq!(actual, expected, "hop {hop}, packet {packet_size}");
            }
        }
    }

    #[test]
    fn stft_and_peak_hold_reuse_output_and_scratch_buffers() {
        let mut stft = StftComputer::new(512, 128);
        let scratch = stft.scratch.as_ptr();
        let row_storage = stft.row.as_ptr();
        let mut resampler = PeakHoldResampler::new(1.5);
        let mut output_storage = None;
        stft.enqueue_samples(&[0.25; 4_096]);
        while let Some(row) = stft.take_row() {
            assert_eq!(row.as_ptr(), row_storage);
            if let Some(output) = resampler.push(row) {
                let storage = output_storage.get_or_insert(output.as_ptr());
                assert_eq!(output.as_ptr(), *storage);
            }
        }
        assert_eq!(stft.scratch.as_ptr(), scratch);
        assert!(output_storage.is_some());
    }

    #[test]
    fn stft_computer_keeps_row_count_with_chunked_input() {
        let mut stft = StftComputer::new(8, 4);
        let input: Vec<f32> = (0u16..24).map(f32::from).collect();
        let mut rows = 0usize;

        for chunk in input.chunks(3) {
            stft.enqueue_samples(chunk);
            rows += stft.take_rows(1).len();
        }
        rows += stft.take_rows(64).len();

        assert_eq!(rows, 5);
        assert_eq!(stft.pending_len(), 4);
    }

    #[test]
    fn stft_computer_no_sample_loss_with_large_packet() {
        // FFT 512, hop 256: a typical audio packet of 4096 samples should
        // produce (4096 - 512) / 256 + 1 = 15 rows when drained one row
        // at a time (the pattern used by session_drain_stft_rows).
        let mut stft = StftComputer::new(512, 256);
        let samples: Vec<f32> = (0u32..4096).map(|i| (i as f32).sin()).collect();
        stft.enqueue_samples(&samples);

        let mut rows = 0usize;
        loop {
            let batch = stft.take_rows(1);
            if batch.is_empty() {
                break;
            }
            // A row is the 257 bins of a 512-point spectrum.
            assert!(batch.iter().all(|row| row.len() == 257));
            rows += batch.len();
        }

        // Exact expected: floor((4096 - 512) / 256) + 1 = 15
        assert_eq!(rows, 15);
    }

    #[test]
    fn overview_batches_keep_every_peak_across_channels_packets_and_folds() {
        for channels in [1, 3, 6] {
            let mut samples = vec![0.0; 10_003 * channels];
            samples[channels - 1] = -0.8;
            samples[4096 * channels] = f32::NAN;
            samples[5000 * channels - 1] = 0.9;
            samples[5000 * channels] = -0.4;
            samples[9999 * channels] = 0.1;
            samples[10_002 * channels] = -1.5;
            let mut waveform = WaveformAccumulator::new(2, 10_000, 1_000);
            for packet in samples.chunks(4500 * channels) {
                assert!(waveform.push_frames(packet, channels, &mut |_, _, _| true, &mut || false));
            }
            assert_eq!(waveform.covered_frames, 10_003);
            assert_eq!(waveform.finish(), [0.9, 1.0]);
        }
    }

    #[test]
    fn overview_accepts_an_incomplete_last_frame() {
        let mut waveform = WaveformAccumulator::new(4, 4, 1);
        assert!(waveform.push_frames(&[0.5, -0.6], 4, &mut |_, _, _| true, &mut || false));
        assert_eq!(waveform.finish(), [0.6]);
    }

    #[test]
    fn peak_hold_resampler_passthrough_at_interval_one() {
        let mut r = PeakHoldResampler::new(1.0);
        let out = r.push(&[3.0, 7.0]).expect("interval=1.0 emits every row");
        assert_eq!(out, vec![3.0, 7.0]);
    }

    #[test]
    fn peak_hold_resampler_integer_factor() {
        let mut r = PeakHoldResampler::new(2.0);
        assert!(r.push(&[2.0, 4.0]).is_none());
        let out = r.push(&[4.0, 6.0]).expect("emits after 2 rows");
        // Peak-hold: max per bin, NOT average.
        assert_eq!(out, vec![4.0, 6.0]);
    }

    #[test]
    fn peak_hold_resampler_fractional_interval() {
        let mut r = PeakHoldResampler::new(1.5);
        // Row 1: accum=1.0 < 1.5, no output.
        assert!(r.push(&[1.0]).is_none());
        // Row 2: accum=2.0 >= 1.5, emit. Remainder=0.5.
        let out = r.push(&[3.0]).expect("emits after 1.5 rows");
        assert_eq!(out, vec![3.0]); // max(1.0, 3.0)
                                    // Row 3: accum=0.5+1.0=1.5 >= 1.5, emit. Remainder=0.0.
                                    // The boundary row (3.0) seeded this window; max(3.0, 5.0) = 5.0.
        let out = r.push(&[5.0]).expect("emits after 1 more row");
        assert_eq!(out, vec![5.0]); // max(boundary=3.0, this=5.0)
                                    // Row 4: accum=1.0 < 1.5, no output.
        assert!(r.push(&[2.0]).is_none());
        // Row 5: accum=2.0 >= 1.5, emit.
        let out = r.push(&[4.0]).expect("emits");
        assert_eq!(out, vec![4.0]); // max(2.0, 4.0)
    }

    #[test]
    fn peak_hold_resampler_preserves_transient() {
        let mut r = PeakHoldResampler::new(4.0);
        assert!(r.push(&[0.1]).is_none());
        assert!(r.push(&[0.1]).is_none());
        assert!(r.push(&[9.0]).is_none()); // transient
        let out = r.push(&[0.1]).expect("emits after 4 rows");
        assert_eq!(out, vec![9.0]); // transient preserved
    }

    #[test]
    fn peak_hold_resampler_clamps_interval_below_one() {
        let mut r = PeakHoldResampler::new(0.5);
        // Should behave as passthrough (interval clamped to 1.0).
        let out = r.push(&[1.0]).expect("clamped to interval=1.0");
        assert_eq!(out, vec![1.0]);
    }

    #[test]
    fn peak_hold_resampler_flush_emits_partial_window() {
        let mut r = PeakHoldResampler::new(3.0);
        assert!(r.push(&[2.0, 4.0]).is_none());
        assert!(r.push(&[5.0, 1.0]).is_none());
        // Two rows buffered, interval=3.0 not reached. Flush emits partial.
        let out = r.flush().expect("flush emits partial window");
        assert_eq!(out, vec![5.0, 4.0]); // peak across the 2 rows
                                         // Second flush returns None (already drained).
        assert!(r.flush().is_none());
    }

    #[test]
    fn peak_hold_resampler_keeps_its_grid_after_a_flush() {
        // Rows pushed after a flush, as a gapless continuation's are,
        // complete the flushed interval without emitting it again, and the
        // next interval starts where the grid puts it.
        let mut r = PeakHoldResampler::new(3.0);
        assert!(r.push(&[2.0]).is_none());
        assert!(r.push(&[5.0]).is_none());
        assert_eq!(r.flush().expect("partial window"), vec![5.0]);
        assert!(r.push(&[7.0]).is_none(), "the flushed interval was sent");
        assert!(r.push(&[1.0]).is_none());
        assert!(r.push(&[3.0]).is_none());
        assert_eq!(r.push(&[2.0]).expect("the next interval"), vec![3.0]);
        // A reset starts a grid with nothing sent.
        assert!(r.push(&[4.0]).is_none());
        assert_eq!(r.flush().expect("partial window"), vec![4.0]);
        r.reset_at_column(0, 1, 1);
        assert!(r.push(&[1.0]).is_none());
        assert!(r.push(&[1.0]).is_none());
        assert_eq!(r.push(&[6.0]).expect("a whole interval"), vec![6.0]);
    }
}
