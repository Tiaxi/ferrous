// SPDX-License-Identifier: GPL-3.0-or-later

//! FLAC frames decode independently. Keep the one sequential file reader
//! (important on network mounts), and hand small batches to decoders. Take
//! them back in file order so that timestamps, errors and peaks are exactly
//! those of a serial pass.

use std::borrow::Cow;
use std::collections::VecDeque;
use std::thread::{self, JoinHandle};

use crossbeam_channel::{bounded, Receiver, Sender};
use symphonia::core::audio::{SampleBuffer, SignalSpec};
use symphonia::core::codecs::{CodecParameters, Decoder, DecoderOptions, CODEC_TYPE_FLAC};
use symphonia::core::errors::{Error, Result};
use symphonia::core::formats::{FormatReader, Packet};

use super::decoders::interleave_f32;

// A read failure ends the stream. A packet that failed to decode can
// instead be followed by good audio, so keep its error with its timestamp.
type Decoded<'a> = (u64, Result<(SignalSpec, Cow<'a, [f32]>)>);
type Batch = Vec<Decoded<'static>>;

pub(super) enum OverviewDecoder {
    Serial {
        decoder: Box<dyn Decoder>,
        buffer: Option<SampleBuffer<f32>>,
    },
    Parallel(FlacOverview),
}

impl OverviewDecoder {
    pub(super) fn new(params: &CodecParameters) -> Result<Self> {
        if let Some(helpers) = FlacOverview::new(params) {
            return Ok(Self::Parallel(helpers));
        }
        let decoder = symphonia::default::get_codecs().make(params, &DecoderOptions::default())?;
        Ok(Self::Serial {
            decoder,
            buffer: None,
        })
    }

    pub(super) fn next(
        &mut self,
        format: &mut dyn FormatReader,
        track: u32,
        cancelled: &mut impl FnMut() -> bool,
    ) -> Result<Option<Decoded<'_>>> {
        match self {
            Self::Parallel(helpers) => helpers.next(format, track, cancelled),
            Self::Serial { decoder, buffer } => loop {
                let packet = format.next_packet()?;
                if packet.track_id() == track {
                    let decoded = decoder.decode(&packet).map(|audio| {
                        let spec = *audio.spec();
                        let buf = super::fft::ensure_sample_buffer(buffer, audio.capacity(), spec);
                        buf.copy_interleaved_ref(audio);
                        (spec, Cow::Borrowed(buf.samples()))
                    });
                    return Ok(Some((packet.ts(), decoded)));
                }
                if cancelled() {
                    return Ok(None);
                }
            },
        }
    }
}

struct Job {
    packets: Vec<Packet>,
    result: Sender<Batch>,
}

pub(super) struct FlacOverview {
    jobs: Option<Sender<Job>>,
    threads: Vec<JoinHandle<()>>,
    pending: VecDeque<Receiver<Batch>>,
    ready: std::vec::IntoIter<Decoded<'static>>,
    end: Option<Error>,
}

impl FlacOverview {
    fn new(params: &CodecParameters) -> Option<Self> {
        if params.codec != CODEC_TYPE_FLAC || params.n_frames.is_some_and(|n| n < 128 * 1024) {
            return None;
        }
        let workers = thread::available_parallelism()
            .ok()?
            .get()
            .saturating_sub(1)
            .min(3);
        (workers >= 2)
            .then(|| Self::start(params, workers))
            .flatten()
    }

    fn start(params: &CodecParameters, workers: usize) -> Option<Self> {
        let (tx, rx) = bounded::<Job>(workers);
        let mut threads = Vec::new();
        for index in 0..workers {
            let mut decoder = symphonia::default::get_codecs()
                .make(params, &DecoderOptions::default())
                .ok()?;
            let jobs = rx.clone();
            let worker = thread::Builder::new()
                .name(format!("ferrous-flac-{index}"))
                .spawn(move || {
                    while let Ok(job) = jobs.recv() {
                        let batch = job
                            .packets
                            .iter()
                            .map(|packet| {
                                let samples = decoder.decode(packet).map(|audio| {
                                    (*audio.spec(), Cow::Owned(interleave_f32(&audio)))
                                });
                                (packet.ts(), samples)
                            })
                            .collect();
                        if job.result.send(batch).is_err() {
                            break;
                        }
                    }
                })
                .ok()?;
            threads.push(worker);
        }
        Some(Self {
            jobs: Some(tx),
            threads,
            pending: VecDeque::new(),
            ready: Vec::new().into_iter(),
            end: None,
        })
    }

    /// Keep at most one batch per helper ahead of the consumer. A read
    /// error follows all successfully read packets, including a short
    /// final batch. Dropping the reader cancels outstanding work.
    fn next(
        &mut self,
        format: &mut dyn FormatReader,
        track: u32,
        cancelled: &mut impl FnMut() -> bool,
    ) -> Result<Option<Decoded<'static>>> {
        if let Some(packet) = self.ready.next() {
            return Ok(Some(packet));
        }
        while self.pending.len() < self.threads.len() && self.end.is_none() {
            let mut packets = Vec::new();
            let mut frames = 0_u64;
            while packets.len() < 8 && frames < 32_768 {
                if cancelled() {
                    return Ok(None);
                }
                match format.next_packet() {
                    Ok(packet) if packet.track_id() == track => {
                        frames = frames.saturating_add(packet.dur());
                        packets.push(packet);
                    }
                    Ok(_) => {}
                    Err(error) => {
                        self.end = Some(error);
                        break;
                    }
                }
            }
            if !packets.is_empty() {
                let (result, rx) = bounded(1);
                self.jobs
                    .as_ref()
                    .expect("sender held until drop")
                    .send(Job { packets, result })
                    .map_err(|_| Error::DecodeError("FLAC helpers stopped"))?;
                self.pending.push_back(rx);
            }
        }
        if let Some(batch) = self.pending.pop_front() {
            self.ready = batch
                .recv()
                .map_err(|_| Error::DecodeError("FLAC helper stopped"))?
                .into_iter();
            Ok(self.ready.next())
        } else {
            Err(self.end.take().expect("empty queue after source ended"))
        }
    }
}

impl Drop for FlacOverview {
    fn drop(&mut self) {
        self.pending.clear();
        self.jobs.take();
        for worker in self.threads.drain(..) {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::analysis::{decoders::probe_audio, test_flac::flac_bytes};

    #[test]
    fn parallel_flac_preserves_packet_order_damage_and_short_tail() {
        let samples: Vec<_> = (0..(35 * 4096 + 203) * 2)
            .map(|n| n % 32_767 - 16_384)
            .collect();
        let data = flac_bytes(&samples, 48_000, 2, 16, Some(13));
        let open = || probe_audio(Box::new(std::io::Cursor::new(data.clone()))).unwrap();
        let mut source = open();
        let track = source.default_track().unwrap();
        let mut reference = symphonia::default::get_codecs()
            .make(&track.codec_params, &DecoderOptions::default())
            .unwrap();
        let mut workers = FlacOverview::start(&track.codec_params, 3).unwrap();
        let id = track.id;
        // A switch during read-ahead stops at the next packet, before
        // returning any queued result from the superseded track.
        let mut old = open();
        let mut superseded = FlacOverview::start(&track.codec_params, 2).unwrap();
        let mut checks = 0;
        assert!(superseded
            .next(old.as_mut(), id, &mut || {
                checks += 1;
                checks > 9
            })
            .unwrap()
            .is_none());
        drop(superseded);

        let mut serial = open();
        let mut count = 0;
        while let Ok(packet) = serial.next_packet() {
            let (ts, result) = workers
                .next(source.as_mut(), id, &mut || false)
                .unwrap()
                .unwrap();
            assert_eq!(ts, packet.ts());
            match (reference.decode(&packet), result) {
                (Ok(audio), Ok((spec, values))) => {
                    assert_eq!(*audio.spec(), spec);
                    assert_eq!(interleave_f32(&audio), values.as_ref());
                }
                (Err(Error::DecodeError(_)), Err(Error::DecodeError(_))) => assert_eq!(count, 13),
                _ => panic!("packet {count} differs"),
            }
            count += 1;
        }
        assert_eq!(count, 36);
        assert!(matches!(workers.next(source.as_mut(), id, &mut || false),
            Err(Error::IoError(err)) if err.kind() == std::io::ErrorKind::UnexpectedEof));
    }
}
