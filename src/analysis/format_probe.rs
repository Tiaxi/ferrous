// SPDX-License-Identifier: GPL-3.0-or-later

//! The Symphonia format reader of a file, chosen by what the file starts
//! with.
//!
//! Symphonia's probe scans up to 1 MiB of a file for the marker of any
//! format it reads, and takes the first it finds, wherever it is. A file
//! in a format Symphonia doesn't read may hold one in its data. A `WavPack`
//! file made from a WAV file keeps the WAV header in its first block, so
//! the probe found `RIFF` there and read the compressed audio as PCM
//! noise. [`probe_format`] takes the same steps as the probe, but accepts
//! a tag or a format only where its marker starts: where the file, or the
//! tag before it, ends. Every other file is left to `GStreamer`.

use symphonia::core::errors::{unsupported_error, Result};
use symphonia::core::formats::{FormatOptions, FormatReader};
use symphonia::core::io::{
    MediaSource, MediaSourceStream, MediaSourceStreamOptions, ReadBytes, SeekBuffered,
};
use symphonia::core::meta::MetadataOptions;
use symphonia::core::probe::Instantiate;

/// The type of the box an MP4 file starts with, after the box's size.
const MP4_FIRST_BOX: &[u8; 4] = b"ftyp";
/// The size of the box size before [`MP4_FIRST_BOX`], which Symphonia's
/// marker leaves out.
const MP4_BOX_SIZE_LEN: u64 = 4;

/// The reader of the format whose marker starts the audio of `source`,
/// after any tags Symphonia reads before it. Its stream ends where the
/// audio does, before tags appended after it.
pub(crate) fn probe_format(
    source: Box<dyn MediaSource>,
    format_opts: FormatOptions,
) -> Result<Box<dyn FormatReader>> {
    let mut mss = MediaSourceStream::new(
        super::stream_end::without_trailing_tags(source),
        MediaSourceStreamOptions::default(),
    );
    let probe = symphonia::default::get_probe();
    let metadata_opts = MetadataOptions::default();
    loop {
        let start = mss.pos();
        let element = probe.next(&mut mss)?;
        if !marker_starts_at(&mut mss, start)? {
            return unsupported_error("format probe: no format marker where the audio starts");
        }
        match element {
            Instantiate::Format(open) => return open(mss, &format_opts),
            Instantiate::Metadata(reader) => {
                reader(&metadata_opts).read_all(&mut mss)?;
            }
        }
    }
}

/// Whether the marker that `mss` was left at starts where the probe began
/// to look for it, at `start`: right there, after the size of an MP4
/// file's first box, or after zero bytes that pad a tag. Leaves `mss` at
/// the marker.
fn marker_starts_at(mss: &mut MediaSourceStream, start: u64) -> Result<bool> {
    let marker = mss.pos();
    let Some(gap) = marker.checked_sub(start) else {
        return Ok(false);
    };
    if gap == 0 {
        return Ok(true);
    }
    if gap == MP4_BOX_SIZE_LEN {
        // The probe read 16 bytes from the marker before it stepped back.
        let mut box_type = [0u8; 4];
        mss.read_buf_exact(&mut box_type)?;
        mss.seek_buffered_rev(box_type.len());
        if &box_type == MP4_FIRST_BOX {
            return Ok(true);
        }
    }
    // Only bytes still in the buffer are checked, so that this reads
    // nothing more of the file.
    let Ok(gap) = usize::try_from(gap) else {
        return Ok(false);
    };
    if gap > mss.read_buffer_len() || mss.seek_buffered(start) != start {
        return Ok(false);
    }
    let mut padding = true;
    for _ in 0..gap {
        padding &= mss.read_byte()? == 0;
    }
    Ok(padding)
}

#[cfg(test)]
pub(super) mod tests {
    use super::*;
    use std::io::Cursor;

    use symphonia::core::codecs::{
        CodecType, CODEC_TYPE_ALAC, CODEC_TYPE_FLAC, CODEC_TYPE_PCM_S16LE,
    };

    /// A WAV file of `frames` frames of silent 16-bit mono PCM at 8 kHz.
    pub(in crate::analysis) fn silent_wav(frames: u32) -> Vec<u8> {
        let data_len = frames * 2;
        let mut bytes = Vec::new();
        bytes.extend_from_slice(b"RIFF");
        bytes.extend_from_slice(&(36 + data_len).to_le_bytes());
        bytes.extend_from_slice(b"WAVEfmt ");
        bytes.extend_from_slice(&16u32.to_le_bytes());
        bytes.extend_from_slice(&1u16.to_le_bytes()); // PCM
        bytes.extend_from_slice(&1u16.to_le_bytes()); // mono
        bytes.extend_from_slice(&8_000u32.to_le_bytes());
        bytes.extend_from_slice(&16_000u32.to_le_bytes());
        bytes.extend_from_slice(&2u16.to_le_bytes());
        bytes.extend_from_slice(&16u16.to_le_bytes());
        bytes.extend_from_slice(b"data");
        bytes.extend_from_slice(&data_len.to_le_bytes());
        bytes.resize(bytes.len() + usize::try_from(data_len).expect("fits"), 0);
        bytes
    }

    /// An ID3v2.4 tag of one text frame and `padding` zero bytes, which its
    /// size counts.
    fn id3v2(padding: u32) -> Vec<u8> {
        let mut frame = Vec::new();
        frame.extend_from_slice(b"TIT2");
        frame.extend_from_slice(&syncsafe(4));
        frame.extend_from_slice(&[0, 0]);
        frame.extend_from_slice(&[3, b'a', b'b', b'c']);
        let size = u32::try_from(frame.len()).expect("fits") + padding;
        let mut bytes = b"ID3\x04\x00\x00".to_vec();
        bytes.extend_from_slice(&syncsafe(size));
        bytes.extend_from_slice(&frame);
        bytes.resize(bytes.len() + usize::try_from(padding).expect("fits"), 0);
        bytes
    }

    fn syncsafe(value: u32) -> [u8; 4] {
        [21, 14, 7, 0].map(|shift| u8::try_from((value >> shift) & 0x7f).expect("7 bits"))
    }

    fn codec_of(bytes: Vec<u8>) -> Result<CodecType> {
        let reader = probe_format(Box::new(Cursor::new(bytes)), FormatOptions::default())?;
        Ok(reader.default_track().expect("a track").codec_params.codec)
    }

    #[test]
    fn a_format_whose_marker_starts_the_file_is_read() {
        assert_eq!(
            codec_of(silent_wav(800)).expect("a WAV file"),
            CODEC_TYPE_PCM_S16LE
        );
    }

    #[test]
    fn a_marker_inside_the_file_is_not_taken_for_its_format() {
        // As a WavPack block starts, with the WAV header it keeps after
        // its own 32-byte header.
        let mut bytes = b"wvpk".to_vec();
        bytes.resize(34, 0x11);
        bytes.extend_from_slice(&silent_wav(800));
        assert!(codec_of(bytes).is_err());
    }

    #[test]
    fn a_format_after_a_tag_is_read() {
        let mut bytes = id3v2(0);
        bytes.extend_from_slice(&silent_wav(800));
        assert_eq!(
            codec_of(bytes).expect("a tagged file"),
            CODEC_TYPE_PCM_S16LE
        );
    }

    #[test]
    fn zero_padding_after_a_tag_is_skipped_but_other_bytes_are_not() {
        let mut padded = id3v2(16);
        padded.extend_from_slice(&[0; 300]);
        padded.extend_from_slice(&silent_wav(800));
        assert_eq!(
            codec_of(padded).expect("a padded tag"),
            CODEC_TYPE_PCM_S16LE
        );

        let mut junk = id3v2(16);
        junk.extend_from_slice(&[0, 0, 7, 0]);
        junk.extend_from_slice(&silent_wav(800));
        assert!(codec_of(junk).is_err());
    }

    #[test]
    fn a_flac_file_after_a_tag_is_read() {
        let samples: Vec<i32> = (0..8_000).map(|i| (i % 64) * 256).collect();
        let mut bytes = id3v2(0);
        bytes.extend_from_slice(&crate::analysis::test_flac::flac_bytes(
            &samples, 8_000, 1, 16, None,
        ));
        assert_eq!(codec_of(bytes).expect("a FLAC file"), CODEC_TYPE_FLAC);
    }

    /// Symphonia's marker of an MP4 file is the type of its first box, after
    /// the box's size.
    #[test]
    fn an_mp4_file_is_read() {
        let bytes = include_bytes!("fixtures/tag-tone.m4a").to_vec();
        assert_eq!(codec_of(bytes).expect("an MP4 file"), CODEC_TYPE_ALAC);
    }

    #[test]
    fn an_mp3_file_is_read() {
        let bytes = include_bytes!("fixtures/seek-tone.mp3").to_vec();
        assert_eq!(
            codec_of(bytes).expect("an MP3 file"),
            symphonia::core::codecs::CODEC_TYPE_MP3
        );
    }
}
