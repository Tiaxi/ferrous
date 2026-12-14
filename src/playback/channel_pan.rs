// SPDX-License-Identifier: GPL-3.0-or-later

//! Pan only an independent downmix. audioconvert negotiates the device
//! format and transforms one input buffer into one output of the same
//! frame count, before resampling. Keep its ordinary output at center.
//! For a noncentral mix, use its input (after gain and mute) to fill the
//! negotiated stereo planes. Slider moves never renegotiate the pipeline.

use std::sync::Arc;

use anyhow::Context;
use gstreamer::{self as gst, prelude::*};
use gstreamer_audio::{AudioBufferRef, AudioInfo, AudioPackFlags};
use parking_lot::Mutex;

use super::channel_mix::ChannelRamp;

#[derive(Default)]
struct Mixer {
    input: Option<AudioInfo>,
    output: Option<AudioInfo>,
    source: Option<gst::Buffer>,
    ramp: ChannelRamp<i8>,
    unpacked: Vec<u8>,
    mixed: Vec<u8>,
}

impl Mixer {
    fn capture(&mut self, buffer: &gst::Buffer, pans: &Arc<[i8]>) {
        self.source = None;
        let Some(input) = &self.input else { return };
        self.ramp
            .prepare_with(pans, input.rate(), |pan| f64::from(pan) / 100.0);
        if self.ramp.active() && !buffer.flags().contains(gst::BufferFlags::GAP) {
            self.source = Some(buffer.clone());
        }
    }

    fn render(&mut self, buffer: &mut gst::Buffer) -> anyhow::Result<()> {
        let (Some(source), Some(input), Some(output)) =
            (self.source.take(), &self.input, &self.output)
        else {
            return Ok(());
        };
        let src = source.map_readable()?;
        let mut dest = AudioBufferRef::from_buffer_ref_writable(buffer.make_mut(), output)?;
        let frames = dest.n_samples();
        anyhow::ensure!(
            src.len() == frames * input.bpf() as usize,
            "unexpected stereo frame count"
        );
        if frames == 0 {
            return Ok(());
        }
        // GStreamer unpacks every PCM format to native F64 or signed S32.
        let float_in = input.format_info().is_float();
        let float_out = output.format_info().is_float();
        let width = if float_in { 8 } else { 4 };
        let stride = if float_out { 8 } else { 4 };
        let channels = input.channels() as usize;
        self.unpacked.resize(frames * channels * width, 0);
        input
            .format_info()
            .unpack(AudioPackFlags::empty(), &mut self.unpacked, &src);
        self.mixed.resize(frames * 2 * stride, 0);
        let planes = dest.n_planes() as usize;
        let scale = 2_147_483_648.0;
        for (frame, samples) in self.unpacked.chunks_exact(channels * width).enumerate() {
            let mut stereo = [0.0; 2];
            for (i, sample) in samples.chunks_exact(width).enumerate() {
                let x = if float_in {
                    f64::from_ne_bytes(sample.try_into()?)
                } else {
                    f64::from(i32::from_ne_bytes(sample.try_into()?)) / scale
                };
                let pan = self.ramp.next_gain(i);
                stereo[0] += x * (1.0 - pan.max(0.0));
                stereo[1] += x * (1.0 + pan.min(0.0));
            }
            for (side, value) in stereo.into_iter().enumerate() {
                let value = value / f64::from(input.channels());
                let index = if planes == 1 {
                    frame * 2 + side
                } else {
                    side * frames + frame
                };
                let slot = &mut self.mixed[index * stride..][..stride];
                if float_out {
                    slot.copy_from_slice(&value.to_ne_bytes());
                } else {
                    // Float-to-integer casts saturate at the PCM limits.
                    #[allow(clippy::cast_possible_truncation)]
                    let word = (value * scale).round() as i32;
                    slot.copy_from_slice(&word.to_ne_bytes());
                }
            }
        }
        for (plane, data) in
            (0..dest.n_planes()).zip(self.mixed.chunks_exact(self.mixed.len() / planes))
        {
            output
                .format_info()
                .pack(AudioPackFlags::empty(), dest.plane_data_mut(plane)?, data);
        }
        Ok(())
    }
}

pub(super) fn install(
    convert: &gst::Element,
    pans: impl Fn() -> Arc<[i8]> + Send + Sync + 'static,
    stereo: impl Fn(bool) + Send + Sync + 'static,
) -> anyhow::Result<()> {
    let sink = convert
        .static_pad("sink")
        .context("missing converter sink")?;
    let src = convert
        .static_pad("src")
        .context("missing converter source")?;
    let probes = gst::PadProbeType::EVENT_DOWNSTREAM | gst::PadProbeType::BUFFER;
    let mixer = Arc::new(Mutex::new(Mixer::default()));
    let capture = Arc::clone(&mixer);
    sink.add_probe(probes, move |_, info| {
        let mut mixer = capture.lock();
        match &info.data {
            Some(gst::PadProbeData::Event(event)) => match event.view() {
                gst::EventView::StreamStart(_) => {
                    mixer.ramp = ChannelRamp::default();
                    mixer.source = None;
                }
                gst::EventView::Caps(caps) => {
                    mixer.input = AudioInfo::from_caps(caps.caps())
                        .ok()
                        .filter(|audio| audio.channels() > 2 && audio.is_unpositioned());
                    mixer.ramp = ChannelRamp::default();
                }
                _ => {}
            },
            Some(gst::PadProbeData::Buffer(buffer)) if mixer.input.is_some() => {
                mixer.capture(buffer, &pans());
            }
            _ => {}
        }
        gst::PadProbeReturn::Ok
    });
    src.add_probe(probes, move |pad, info| {
        let mut mixer = mixer.lock();
        match &mut info.data {
            Some(gst::PadProbeData::Event(event)) => {
                if let gst::EventView::Caps(caps) = event.view() {
                    mixer.output = AudioInfo::from_caps(caps.caps())
                        .ok()
                        .filter(|audio| audio.channels() == 2);
                    stereo(mixer.output.is_some());
                }
            }
            Some(gst::PadProbeData::Buffer(buffer)) => {
                if let Err(error) = mixer.render(buffer) {
                    if let Some(element) = pad.parent_element() {
                        gst::element_error!(
                            element,
                            gst::StreamError::Failed,
                            ("Cannot pan channels: {error}")
                        );
                    }
                    return gst::PadProbeReturn::Drop;
                }
            }
            _ => {}
        }
        gst::PadProbeReturn::Ok
    });
    Ok(())
}
