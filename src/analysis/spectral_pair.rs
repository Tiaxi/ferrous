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

// A raised cosine on a logarithmic frequency scale. The high end also
// picks up blue. These weights apply to amplitudes *before* dB conversion.
pub(crate) fn prism(hz: f32) -> [f32; 3] {
    let ramp = |a: f32, b: f32| ((hz / a).ln() / (b / a).ln()).clamp(0.0, 1.0);
    let ease = |t: f32| (1.0 - (std::f32::consts::PI * t).cos()) * 0.5;
    let low = ramp(30., 100.);
    let mid = ramp(100., 1100.);
    let high = ramp(1100., 3200.);
    let top = ramp(3200., 24000.);
    [
        ease(high - top),
        0.707 * ease(mid - high),
        ease(low - mid + 0.3 * top),
    ]
}

// In each row R,G,B are summed magnitudes. Keep the loudest contributing
// bin separately for the readout: the mixed colour has no unique frequency.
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
            floor: small_usize_to_f32(size) * 0.35875 * 0.5 * 1e-5,
            row: vec![0.; ROWS * 5],
        }
    }

    // Rows run bottom to top, matching the spectrogram's storage order.
    fn point(&self, a: Complex32, b: Complex32) -> Option<(f32, f32)> {
        let (left, right) = (a.norm(), b.norm());
        let peak = left.max(right);
        if !peak.is_finite() || peak <= 0. || !left.is_finite() || !right.is_finite() {
            return None;
        }
        let position = if self.pair.phase {
            if left.min(right) < self.floor {
                return None;
            }
            (b * a.conj()).arg() / std::f32::consts::PI
        } else {
            (right - left) / peak
        };
        Some(((1. - position) * 180., peak))
    }

    fn project(&mut self, left: &[Complex32], right: &[Complex32]) {
        self.row.fill(0.);
        let mut previous: Option<(f32, f32)> = None;
        for (bin, (&a, &b)) in left
            .iter()
            .zip(right)
            .enumerate()
            .take(self.weights.len())
            .skip(1)
        {
            let Some((y, level)) = self.point(a, b) else {
                previous = None;
                continue;
            };
            let color = self.weights[bin];
            // Interpolate adjacent bins, never across the phase discontinuity.
            if let Some((prev, amplitude)) = previous {
                if !self.pair.phase || (y - prev).abs() < 180. {
                    self.add((y + prev) * 0.5, (level + amplitude) * 0.5, bin, color);
                }
            }
            self.add(y, level, bin, color);
            // The phase axis wraps. A trace at opposite polarity belongs
            // on both edges, including when the FFT gives signed zero.
            if self.pair.phase && (y - 180.).abs() > 178.5 {
                self.add(
                    if y < 180. { y + 360. } else { y - 360. },
                    level,
                    bin,
                    color,
                );
            }
            previous = Some((y, level));
        }
        for row in self.row.chunks_exact_mut(5) {
            for v in &mut row[..4] {
                *v *= *v;
            }
        }
    }

    fn add(&mut self, y: f32, level: f32, bin: usize, color: [f32; 3]) {
        // The clamped position lies within the 361-row axis.
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let center = y.round().clamp(0., 360.) as usize;
        for i in center.saturating_sub(1)..=(center + 1).min(ROWS - 1) {
            let distance = (y - small_usize_to_f32(i)).abs();
            let strength = level * (1. - distance / 1.5).max(0.).powi(2);
            let row = &mut self.row[i * 5..][..5];
            for (dst, weight) in row.iter_mut().zip(color) {
                *dst += strength * weight;
            }
            if strength > row[3] {
                row[3] = strength;
                row[4] = small_usize_to_f32(bin);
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
        let Some(row) = hold.push_with(&self.row, |peak, row| {
            for (p, r) in peak.chunks_exact_mut(5).zip(row.chunks_exact(5)) {
                if r[3] > p[3] {
                    p[4] = r[4];
                }
                for i in 0..4 {
                    p[i] = p[i].max(r[i]);
                }
            }
        }) else {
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
    fn prism_distinguishes_bass_mids_and_treble_and_mixes_coincident_tones() {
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
        spectrum[4].re = 10.;
        spectrum[137].re = 5.;
        plot.project(&spectrum, &spectrum);
        let pixel = &plot.row[180 * 5..];
        assert!(pixel[0] > 0. && pixel[2] > 0.);
        assert!((pixel[4] - 4.).abs() < f32::EPSILON);
    }
}
