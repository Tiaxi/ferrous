// SPDX-License-Identifier: GPL-3.0-or-later

//! Project simultaneous complex spectra onto a shared pan or phase axis.
//! One output lane, irrespective of how many channels the recording has.

use realfft::num_complex::Complex32;

use super::fft::{PeakHoldResampler, StftComputer};
use super::frequency_cap::shown_bins;
use super::quantize::append_pair;
use super::{small_usize_to_f32, SpectrogramViewMode};

pub(crate) const ROWS: usize = 361;
pub(crate) const COLUMN_BYTES: usize = ROWS * 6;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SpectralPair {
    pub phase: bool,
    pub first: u8,
    pub second: u8,
}

impl SpectralPair {
    pub(super) fn available(self, channels: usize) -> bool {
        self.first != self.second && usize::from(self.first.max(self.second)) < channels
    }

    pub(crate) fn tag(self) -> u32 {
        u32::from_le_bytes([if self.phase { 3 } else { 2 }, self.first, self.second, 0])
    }
}

/// Keep the ordinary lane preference while a pair overrides it.
#[derive(Clone, Copy, Debug, Default)]
pub(super) struct SpectralView {
    pub mode: SpectrogramViewMode,
    pub pair: Option<SpectralPair>,
}

impl From<SpectrogramViewMode> for SpectralView {
    fn from(mode: SpectrogramViewMode) -> Self {
        Self { mode, pair: None }
    }
}

impl SpectralView {
    pub fn lanes(self, channels: usize) -> usize {
        if self.pair.is_some() || self.mode == SpectrogramViewMode::Downmix {
            1
        } else {
            channels
        }
    }

    pub fn column_bytes(self, size: usize, rate: u32, capped: bool) -> usize {
        if self.pair.is_some() {
            COLUMN_BYTES
        } else {
            shown_bins(size, rate, capped)
        }
    }
}

// Raised cosines on a logarithmic frequency scale. Give mids and highs
// equal gain and leave headroom for the stronger bass bins. The blue
// that returns at the top of the spectrum is independent of the bass.
pub(crate) fn prism(hz: f32) -> [f32; 3] {
    let ramp = |a: f32, b: f32| ((hz / a).ln() / (b / a).ln()).clamp(0.0, 1.0);
    let ease = |t: f32| (1.0 - (std::f32::consts::PI * t).cos()) * 0.5;
    let low = ramp(30., 100.);
    let mid = ramp(100., 1100.);
    let high = ramp(1100., 3200.);
    let top = ramp(3200., 24000.);
    [
        ease(high - top),
        ease(mid - high),
        0.6 * ease(low - mid) + ease(0.3 * top),
    ]
}

// Sum magnitudes for colour so a single strong bass bin doesn't drown
// out many quieter bins in the same row. Keep the unweighted peak power
// and its bin for the readout and for choosing the window to show.
pub(super) struct PairProjection {
    pub pair: SpectralPair,
    weights: Vec<[f32; 3]>,
    floor: f32,
    row: Vec<f32>,
}

impl PairProjection {
    pub fn new(pair: SpectralPair, size: usize, rate: u32, capped: bool) -> Self {
        let hz = super::usize_to_f32_approx(rate as usize) / small_usize_to_f32(size);
        Self {
            pair,
            weights: (0..shown_bins(size, rate, capped))
                .map(|bin| prism(small_usize_to_f32(bin) * hz))
                .collect(),
            // -100 dBFS, relative to a full-scale windowed sinusoid.
            floor: (small_usize_to_f32(size) * 0.35875 * 0.5 * 1e-5).powi(2),
            row: vec![0.; ROWS * 5],
        }
    }

    // Rows run bottom to top, matching the spectrogram's storage order.
    fn point(&self, a: Complex32, b: Complex32) -> Option<(f32, f32)> {
        let (left, right) = (a.norm_sqr(), b.norm_sqr());
        let peak = left.max(right);
        if peak <= 0. || !left.is_finite() || !right.is_finite() {
            return None;
        }
        let position = if self.pair.phase {
            if left.min(right) < self.floor {
                return None;
            }
            (b * a.conj()).arg() / std::f32::consts::PI
        } else {
            // (|b| - |a|) / max(|a|, |b|), with a single square root.
            (1. - (left.min(right) / peak).sqrt()).copysign(right - left)
        };
        Some(((1. - position) * 180., peak))
    }

    fn project(&mut self, left: &[Complex32], right: &[Complex32]) {
        self.row.fill(0.);
        for (bin, ((&a, &b), &color)) in left
            .iter()
            .zip(right)
            .zip(&self.weights)
            .enumerate()
            .skip(1)
        {
            let Some((y, power)) = self.point(a, b) else {
                continue;
            };
            // Share a bin between its two nearest rows. Neighbouring FFT
            // bins may have unrelated positions, so never draw between them.
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let lower = y as usize;
            let fraction = y - small_usize_to_f32(lower);
            let bin = small_usize_to_f32(bin);
            let magnitude = power.sqrt();
            let rgb = color.map(|weight| weight * magnitude);
            Self::add(&mut self.row, lower, power, bin, rgb, 1. - fraction);
            if lower < ROWS - 1 {
                Self::add(&mut self.row, lower + 1, power, bin, rgb, fraction);
            }
        }
        // Opposite polarity is a single position, shared by both ends of
        // the phase axis. Include contributions from either side of the wrap.
        if self.pair.phase {
            let (rows, last) = self.row.split_at_mut((ROWS - 1) * 5);
            let first = &mut rows[..5];
            for i in 0..3 {
                first[i] += last[i];
            }
            if last[3] > first[3] {
                first[3..].copy_from_slice(&last[3..]);
            }
            last.copy_from_slice(first);
        }
    }

    fn add(rows: &mut [f32], index: usize, power: f32, bin: f32, rgb: [f32; 3], share: f32) {
        let row = &mut rows[index * 5..][..5];
        for i in 0..3 {
            row[i] += share * rgb[i];
        }
        let power = share * power;
        if power > row[3] {
            row[3] = power;
            row[4] = bin;
        }
    }

    // Keep a single instant's colour together with its peak and frequency.
    // Independent maxima would turn successive red, green and blue tones white.
    fn hold_rows(peak: &mut [f32], row: &[f32]) {
        for (p, r) in peak.chunks_exact_mut(5).zip(row.chunks_exact(5)) {
            if r[3] > p[3] {
                p.copy_from_slice(r);
            }
        }
    }

    pub fn append(
        &mut self,
        stfts: &mut [StftComputer],
        hold: &mut PeakHoldResampler,
        chunk: &mut Vec<u8>,
    ) -> Option<bool> {
        let [left, right] = stfts else {
            return None;
        };
        if !left.has_row() || !right.has_row() {
            return None;
        }
        let size = left.fft_size();
        self.project(left.take_complex()?, right.take_complex()?);
        let Some(row) = hold.push_with(&self.row, Self::hold_rows) else {
            return Some(false);
        };
        append_pair(chunk, row, size);
        Some(true)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f32::consts::TAU;

    fn tone(phase: bool, a: f32, b: f32, shift: f32, bin: u16) -> Vec<u8> {
        let mut projection = PairProjection::new(
            SpectralPair {
                phase,
                first: 0,
                second: 1,
            },
            2048,
            48_000,
            false,
        );
        let mut stfts = [StftComputer::new(2048, 512), StftComputer::new(2048, 512)];
        for (stft, (level, angle)) in stfts.iter_mut().zip([(a, 0.), (b, shift)]) {
            let samples: Vec<_> = (0_u16..2048)
                .map(|i| level * (TAU * f32::from(i) * f32::from(bin) / 2048. + angle).sin())
                .collect();
            stft.enqueue_samples(&samples);
        }
        let mut column = Vec::new();
        assert_eq!(
            projection.append(&mut stfts, &mut PeakHoldResampler::new(1.), &mut column),
            Some(true)
        );
        assert_eq!(column.len(), COLUMN_BYTES);
        column
    }

    #[test]
    fn pan_uses_magnitude_and_phase_uses_second_minus_first() {
        for (phase, a, b, shift, expected) in [
            (false, 1., 0., 0., 360),
            (false, 0., 1., 0., 0),
            (false, 1., 0.5, 0., 270),
            (false, 1., 1., TAU / 2., 180),
            (true, 1., 1., 0., 180),
            (true, 1., 1., TAU / 4., 90),
            (true, 1., 1., -TAU / 4., 270),
        ] {
            let column = tone(phase, a, b, shift, 47);
            let (row, pixel) = column
                .chunks_exact(6)
                .enumerate()
                .max_by_key(|(_, p)| p[3])
                .unwrap();
            assert_eq!(row, expected);
            assert_eq!(u16::from_le_bytes([pixel[4], pixel[5]]), 47);
        }
        let inverted = tone(true, 1., -1., 0., 47);
        assert!(inverted[3].min(inverted[360 * 6 + 3]) > 240);
        assert_eq!(inverted[180 * 6 + 3], 0);
        for (phase, a, b) in [
            (true, 1., 0.),
            (true, 1e-7, 1.),
            (true, 0., 0.),
            (false, 0., 0.),
        ] {
            assert!(tone(phase, a, b, 0., 47).iter().all(|&v| v == 0));
        }
    }

    #[test]
    fn held_colour_and_readout_come_from_the_same_window() {
        let mut hold = PeakHoldResampler::new(2.5);
        let red = [4., 0., 0., 4., 137.];
        let green = [0., 2., 0., 3., 47.];
        let blue = [0., 0., 1., 1., 4.];
        let silent = [0.; 5];
        for row in [&green, &red] {
            assert!(hold.push_with(row, PairProjection::hold_rows).is_none());
        }
        assert_eq!(
            hold.push_with(&blue, PairProjection::hold_rows),
            Some(red.as_slice())
        );
        // The boundary window also contributes to the next interval.
        assert!(hold.push_with(&silent, PairProjection::hold_rows).is_none());
        assert_eq!(
            hold.push_with(&silent, PairProjection::hold_rows),
            Some(blue.as_slice())
        );
    }

    #[test]
    fn neighbouring_bins_do_not_invent_a_position_between_them() {
        for phase in [false, true] {
            let mut plot = PairProjection::new(
                SpectralPair {
                    phase,
                    first: 0,
                    second: 1,
                },
                2048,
                48_000,
                false,
            );
            // Swapping the channels mirrors both pan and phase about zero.
            let a = Complex32::new(2., 0.);
            let b = Complex32::new(1., -1.);
            let left = [Complex32::default(), a, b];
            let right = [Complex32::default(), b, a];
            plot.project(&left, &right);

            assert!(plot.row.chunks_exact(5).take(180).any(|p| p[3] > 0.));
            assert_eq!(plot.row[180 * 5 + 3], 0.);
            assert!(plot.row.chunks_exact(5).skip(181).any(|p| p[3] > 0.));
        }
    }

    #[test]
    fn prism_distinguishes_bass_mids_and_treble_and_mixes_coincident_tones() {
        use crate::analysis::quantize::reference_level;

        for (bin, channel) in [(4, 2), (47, 1), (137, 0)] {
            let column = tone(false, 1., 1., 0., bin);
            let rgb = &column[180 * 6..][..3];
            assert_eq!(
                rgb.iter().position(|v| Some(v) == rgb.iter().max()),
                Some(channel)
            );
        }
        let mut plot = PairProjection::new(
            SpectralPair {
                phase: false,
                first: 0,
                second: 1,
            },
            2048,
            48_000,
            false,
        );
        let mut spectrum = vec![Complex32::default(); 1025];
        // Several weaker treble bins add up in colour while the single
        // louder bass bin still supplies the frequency and dB readout.
        spectrum[4].re = 10.;
        spectrum[137].re = 5.;
        spectrum[138].re = 5.;
        plot.project(&spectrum, &spectrum);
        let mut column = Vec::new();
        append_pair(&mut column, &plot.row, 2048);
        let pixel = &column[180 * 6..];
        let red = 5. * (plot.weights[137][0] + plot.weights[138][0]);
        assert_eq!(pixel[0], reference_level(red * red, 2048));
        assert!(pixel[2] > 0);
        assert_eq!(pixel[3], reference_level(10. * 10., 2048));
        assert_eq!(u16::from_le_bytes([pixel[4], pixel[5]]), 4);
    }
}
