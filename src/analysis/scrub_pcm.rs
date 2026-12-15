// SPDX-License-Identifier: GPL-3.0-or-later

//! A private decoder for the scrub output. Use the same timestamp and gap
//! handling as the detail view without waiting behind unrelated view reads.
use std::f64::consts::PI;
use std::path::Path;
use std::sync::OnceLock;
use std::time::Duration;

use super::decoders::channel_sample;
use super::f64_to_u64_saturating;
use super::waveform_service::{WaveformSession, TILE_FRAMES};

// Scrub speed never exceeds 1x. Reconstruct the source at its original
// Nyquist limit so slowing down does not bring spectral images into the
// audible band. A symmetric kernel needs no delay on the source timeline.
const RADIUS: u32 = 32;
const TAPS: usize = 2 * RADIUS as usize;
const PHASES: u32 = 512;
type Kernel = [f64; TAPS];

fn kernels() -> &'static [Kernel] {
    static TABLE: OnceLock<Vec<Kernel>> = OnceLock::new();
    TABLE.get_or_init(|| {
        (0..=PHASES)
            .map(|phase| {
                let fraction = f64::from(phase) / f64::from(PHASES);
                let mut taps = [0.0; TAPS];
                for (i, weight) in (1_u32..).zip(&mut taps) {
                    let x = PI * (f64::from(i) - f64::from(RADIUS) - fraction);
                    let angle = x / f64::from(RADIUS);
                    let blackman = 0.42 + 0.5 * angle.cos() + 0.08 * (2.0 * angle).cos();
                    *weight = if x == 0.0 {
                        1.0
                    } else {
                        blackman * x.sin() / x
                    };
                }
                // Unit DC gain at every fractional position.
                let sum: f64 = taps.iter().sum();
                for weight in &mut taps {
                    *weight /= sum;
                }
                taps
            })
            .collect()
    })
}

pub(crate) struct Samples {
    kernels: &'static [Kernel],
    source: WaveformSession,
    // Adjacent interleaved tiles allow interpolation across a tile boundary.
    tiles: [Option<(u64, Vec<f32>)>; 2],
    pub rate: u32,
    pub channels: usize,
    pub mask: u64,
    order: Vec<usize>,
    end: f64,
}

impl Samples {
    pub fn open(path: &Path, audio_track: u32, duration: Duration) -> anyhow::Result<Self> {
        let source = WaveformSession::open_track(path, audio_track)?;
        anyhow::ensure!(source.channels <= 64, "unsupported channel count");
        let rate = source.sample_rate;
        let positions = source.channel_positions();
        let mut order: Vec<_> = (0..source.channels).collect();
        let mut mask = positions.iter().fold(0, |mask, p| mask | p.to_mask());
        if positions.len() == source.channels && mask.count_ones() as usize == source.channels {
            order.sort_unstable_by_key(|&i| positions[i].to_mask());
        } else {
            mask = 0;
        }
        Ok(Self {
            kernels: kernels(),
            channels: source.channels,
            mask,
            order,
            rate,
            source,
            tiles: [None, None],
            end: if duration.is_zero() {
                f64::INFINITY
            } else {
                duration.as_secs_f64() * f64::from(rate)
            },
        })
    }

    pub fn end(&self) -> f64 {
        self.end
    }

    fn load(&mut self, index: u64, cancelled: &impl Fn() -> bool) -> anyhow::Result<()> {
        let slot = (index % 2) as usize;
        if self.tiles[slot]
            .as_ref()
            .is_some_and(|(key, _)| *key == index)
        {
            return Ok(());
        }
        let tile = self.source.tile(index, cancelled)?;
        if let Some(end) = self.source.eof_frame() {
            // Frame numbers up to 2^53 are exact, even decades of audio.
            #[allow(clippy::cast_precision_loss)]
            let frames = end as f64;
            self.end = frames;
        }
        let mut data = vec![0.0; usize::try_from(TILE_FRAMES)? * self.channels];
        for packet in &tile.segments {
            let start = usize::try_from(packet.first_frame - index * TILE_FRAMES)?;
            for (dest, frame) in data
                .chunks_exact_mut(self.channels)
                .skip(start)
                .zip(packet.samples.chunks_exact(packet.channels))
            {
                for (value, &channel) in dest.iter_mut().zip(&self.order) {
                    *value = channel_sample(frame, channel);
                }
            }
        }
        self.tiles[slot] = Some((index, data));
        Ok(())
    }

    /// Include the filter wings in either direction. A block plus both
    /// wings fits within two adjacent tiles, even during a reversal.
    pub fn prepare(
        &mut self,
        position: f64,
        frames: usize,
        cancelled: &impl Fn() -> bool,
    ) -> anyhow::Result<()> {
        let reach = frames as u64 + u64::from(RADIUS);
        anyhow::ensure!(2 * reach < TILE_FRAMES, "scrub block too large");
        let center = f64_to_u64_saturating(position.min(self.end));
        let first = center.saturating_sub(reach) / TILE_FRAMES;
        let last = center
            .saturating_add(reach)
            .min(f64_to_u64_saturating(self.end).saturating_sub(1))
            / TILE_FRAMES;
        for index in first..=last {
            self.load(index, cancelled)?;
        }
        Ok(())
    }

    fn frame(&self, frame: u64) -> &[f32] {
        let slot = ((frame / TILE_FRAMES) % 2) as usize;
        let offset = (frame % TILE_FRAMES) as usize * self.channels;
        let (_, data) = self.tiles[slot].as_ref().expect("prepared scrub block");
        &data[offset..offset + self.channels]
    }

    pub fn interpolate(&self, position: f64, out: &mut [f32]) {
        let last = f64_to_u64_saturating(self.end).saturating_sub(1);
        let left = f64_to_u64_saturating(position).min(last);
        if position.fract() == 0.0 {
            out.copy_from_slice(self.frame(left));
            return;
        }

        // Blend adjacent phases rather than quantizing the read head.
        let phase = position.fract() * f64::from(PHASES);
        let index =
            usize::try_from(f64_to_u64_saturating(phase)).expect("phase index below PHASES");
        let blend = phase.fract();
        let mut sums = [0.0; 64];
        let sums = &mut sums[..self.channels];
        for (tap, (&a, &b)) in
            (1_u64..).zip(self.kernels[index].iter().zip(&self.kernels[index + 1]))
        {
            let weight = a + blend * (b - a);
            let frame = (left + tap).saturating_sub(u64::from(RADIUS)).min(last);
            for (sum, &sample) in sums.iter_mut().zip(self.frame(frame)) {
                *sum += f64::from(sample) * weight;
            }
        }
        for (sample, &sum) in out.iter_mut().zip(sums.iter()) {
            // Round once, after accumulating at higher precision than F32 PCM.
            #[allow(clippy::cast_possible_truncation)]
            let value = sum as f32;
            *sample = value;
        }
    }
}
