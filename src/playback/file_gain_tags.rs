// SPDX-License-Identifier: GPL-3.0-or-later

//! The gain tags of the files whose streams `GStreamer` sends without them,
//! read from the file itself.
//!
//! - A raw AC3 or DTS file keeps its tags in an `APEv2` tag appended to
//!   its frames, which the playback source hides from the parser (see
//!   `raw_audio::byte_filter`), so that the parser sees only clean frames.
//! - A WAV file keeps them as `ID3v2` `TXXX` frames in its `id3 ` chunk,
//!   which `wavparse` skips.
//!
//! The playback source reads these tags on its reader, before the file's
//! audio (see `file_source`), and `source_gain_tags` sends them with the
//! stream, as a demuxer sends other files' tags.

use std::fs::File;
use std::io::{self, BufReader, Read, Seek, SeekFrom};
use std::os::unix::fs::FileExt;
use std::path::Path;

use lofty::config::ParseOptions;
use lofty::file::AudioFile;
use lofty::id3::v2::{ExtendedTextFrame, Frame};
use lofty::iff::wav::WavFile;

use super::replay_gain::GainTags;
use crate::raw_audio::{is_raw_surround_file, read_appended_apev2_text_items_at};

/// Whether `GStreamer` leaves out the gain tags of the file at `path`, which
/// [`read_gain_tags`] then reads.
pub(crate) fn reads_gain_tags(path: &Path) -> bool {
    is_raw_surround_file(path) || is_wav_file(path)
}

fn is_wav_file(path: &Path) -> bool {
    path.extension()
        .and_then(|extension| extension.to_str())
        .is_some_and(|extension| {
            extension.eq_ignore_ascii_case("wav") || extension.eq_ignore_ascii_case("wave")
        })
}

/// The gain tags of `file`, opened at `path`, a file for which
/// [`reads_gain_tags`] holds: those of the file the handle reads, whichever
/// file is at the path by now. Reads at offsets, leaving the file's position
/// as it is. No tags for a file whose tags cannot be read.
pub(crate) fn read_gain_tags(path: &Path, file: &File) -> GainTags {
    let Ok(file_len) = file.metadata().map(|metadata| metadata.len()) else {
        return GainTags::default();
    };
    if is_raw_surround_file(path) {
        let items = read_appended_apev2_text_items_at(file, file_len, is_gain_key);
        return GainTags::from_text_items(
            items
                .iter()
                .map(|(key, value)| (key.as_str(), value.as_str())),
        );
    }
    if is_wav_file(path) {
        return wav_gain_tags(path, file, file_len);
    }
    GainTags::default()
}

fn is_gain_key(key: &str) -> bool {
    key.get(..11)
        .is_some_and(|prefix| prefix.eq_ignore_ascii_case("REPLAYGAIN_"))
}

/// The gains in the `ID3v2` tag of a WAV file's `id3 ` chunk. lofty finds the
/// chunk by its header, skipping the audio unread.
fn wav_gain_tags(path: &Path, file: &File, file_len: u64) -> GainTags {
    let read = || {
        let mut reader = BufReader::new(OffsetReader {
            file,
            position: 0,
            len: file_len,
        });
        let options = ParseOptions::new()
            .read_properties(false)
            .read_cover_art(false);
        WavFile::read_from(&mut reader, options)
    };
    let Ok(wav) = crate::panic_guard::guard_tag_read(path, read) else {
        return GainTags::default();
    };
    let Some(id3v2) = wav.id3v2() else {
        return GainTags::default();
    };
    GainTags::from_text_items(id3v2.into_iter().filter_map(|frame| match frame {
        Frame::UserText(ExtendedTextFrame {
            description,
            content,
            ..
        }) => Some((description.as_ref(), content.as_ref())),
        _ => None,
    }))
}

/// Reads a file at offsets of its own, leaving the file's position, which
/// the file's other readers may share, as it is.
struct OffsetReader<'a> {
    file: &'a File,
    position: u64,
    len: u64,
}

impl Read for OffsetReader<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let read = self.file.read_at(buf, self.position)?;
        self.position += read as u64;
        Ok(read)
    }
}

impl Seek for OffsetReader<'_> {
    fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
        let position = match to {
            SeekFrom::Start(offset) => Some(offset),
            SeekFrom::End(delta) => self.len.checked_add_signed(delta),
            SeekFrom::Current(delta) => self.position.checked_add_signed(delta),
        };
        self.position = position.ok_or_else(|| {
            io::Error::new(io::ErrorKind::InvalidInput, "seek before the file's start")
        })?;
        Ok(self.position)
    }
}

#[cfg(test)]
mod tests {
    use super::{read_gain_tags, reads_gain_tags};
    use crate::playback::replay_gain::GainTags;
    use crate::raw_audio::build_test_apev2_tag;
    use lofty::config::WriteOptions;
    use lofty::prelude::TagExt;
    use lofty::tag::{ItemKey, Tag, TagType};
    use std::path::{Path, PathBuf};

    struct Dir(PathBuf);

    impl Dir {
        fn new(name: &str) -> Self {
            let dir = std::env::temp_dir().join(format!(
                "ferrous-file-gain-tags-{name}-{}",
                std::process::id()
            ));
            let _ = std::fs::remove_dir_all(&dir);
            std::fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }

        fn write(&self, name: &str, bytes: &[u8]) -> PathBuf {
            let path = self.0.join(name);
            std::fs::write(&path, bytes).unwrap();
            path
        }
    }

    impl Drop for Dir {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    fn read(path: &Path) -> GainTags {
        let file = std::fs::File::open(path).unwrap();
        read_gain_tags(path, &file)
    }

    const ALL: GainTags = GainTags {
        track_gain: Some(-6.4),
        track_peak: Some(0.5),
        album_gain: Some(-3.0),
        album_peak: Some(0.6),
    };

    /// A mono 16-bit WAV file of a short sawtooth.
    fn wav() -> Vec<u8> {
        let samples: Vec<i32> = (0..4_800).map(|frame| (frame % 40) * 400 - 8_000).collect();
        crate::playback::gain_fixtures::wav_bytes(48_000, 16, &samples)
    }

    fn tag_id3v2(path: &Path, items: &[(ItemKey, &str)]) {
        let mut tag = Tag::new(TagType::Id3v2);
        for (key, value) in items {
            assert!(tag.insert_text(*key, (*value).to_owned()));
        }
        tag.save_to_path(path, WriteOptions::default()).unwrap();
    }

    #[test]
    fn only_raw_surround_and_wav_files_are_read() {
        for name in ["a.ac3", "a.DTS", "a.wav", "a.WAVE"] {
            assert!(reads_gain_tags(Path::new(name)), "{name}");
        }
        for name in ["a.flac", "a.mp3", "a.opus", "a.m4a", "a.ape", "wav"] {
            assert!(!reads_gain_tags(Path::new(name)), "{name}");
        }
    }

    #[test]
    fn a_raw_surround_files_gains_come_from_its_appended_apev2_tag() {
        let dir = Dir::new("ape");
        let tag = build_test_apev2_tag(
            &[
                ("Title", "Tone"),
                ("REPLAYGAIN_TRACK_GAIN", "-6.40 dB"),
                ("replaygain_track_peak", "0.500000"),
                ("ReplayGain_Album_Gain", "-3.00 dB"),
                ("REPLAYGAIN_ALBUM_PEAK", "0.600000\0"),
            ],
            true,
        );
        let mut bytes = crate::raw_audio::TEST_AC3.to_vec();
        bytes.extend_from_slice(&tag);
        assert_eq!(read(&dir.write("a.ac3", &bytes)), ALL);
        let mut bytes = crate::raw_audio::TEST_DTS.to_vec();
        bytes.extend_from_slice(&tag);
        assert_eq!(read(&dir.write("a.dts", &bytes)), ALL);
        // A footer without its header.
        let tag = build_test_apev2_tag(&[("REPLAYGAIN_TRACK_GAIN", "+2.5 dB")], false);
        let mut bytes = crate::raw_audio::TEST_AC3.to_vec();
        bytes.extend_from_slice(&tag);
        assert_eq!(
            read(&dir.write("footer.ac3", &bytes)),
            GainTags {
                track_gain: Some(2.5),
                ..GainTags::default()
            }
        );
    }

    #[test]
    fn a_large_item_before_the_gains_is_skipped_unread() {
        let dir = Dir::new("ape-large");
        // Longer than the window that items are read in, so the gains lie
        // in a later window.
        let picture = "x".repeat(40_000);
        let tag = build_test_apev2_tag(
            &[
                ("Cover Art (Front)", &picture),
                ("REPLAYGAIN_TRACK_GAIN", "-6.40 dB"),
                ("REPLAYGAIN_TRACK_PEAK", "0.500000"),
                ("REPLAYGAIN_ALBUM_GAIN", "-3.00 dB"),
                ("REPLAYGAIN_ALBUM_PEAK", "0.600000"),
            ],
            true,
        );
        let mut bytes = crate::raw_audio::TEST_AC3.to_vec();
        bytes.extend_from_slice(&tag);
        assert_eq!(read(&dir.write("a.ac3", &bytes)), ALL);
    }

    #[test]
    fn a_damaged_tag_gives_the_gains_before_the_damage() {
        let dir = Dir::new("ape-damaged");
        let mut tag = build_test_apev2_tag(
            &[
                ("REPLAYGAIN_TRACK_GAIN", "-6.40 dB"),
                ("REPLAYGAIN_ALBUM_GAIN", "-3.00 dB"),
            ],
            true,
        );
        // The second item's value claims to run past the tag.
        let second = 32 + 8 + "REPLAYGAIN_TRACK_GAIN".len() + 1 + "-6.40 dB".len();
        tag[second..second + 4].copy_from_slice(&u32::MAX.to_le_bytes());
        let mut bytes = crate::raw_audio::TEST_AC3.to_vec();
        bytes.extend_from_slice(&tag);
        assert_eq!(
            read(&dir.write("a.ac3", &bytes)),
            GainTags {
                track_gain: Some(-6.4),
                ..GainTags::default()
            }
        );
    }

    #[test]
    fn files_without_gain_tags_have_none() {
        let dir = Dir::new("none");
        assert!(read(&dir.write("plain.ac3", crate::raw_audio::TEST_AC3)).is_empty());
        let mut bytes = crate::raw_audio::TEST_AC3.to_vec();
        bytes.extend_from_slice(&build_test_apev2_tag(&[("Title", "Tone")], true));
        assert!(read(&dir.write("titled.ac3", &bytes)).is_empty());
        assert!(read(&dir.write("short.dts", b"APETAGEX")).is_empty());
        assert!(read(&dir.write("plain.wav", &wav())).is_empty());
        assert!(read(&dir.write("not-riff.wav", b"fLaC and then some")).is_empty());
        assert!(read(&dir.write("empty.wav", b"")).is_empty());
    }

    #[test]
    fn a_wav_files_gains_come_from_the_id3v2_tag_of_its_id3_chunk() {
        let dir = Dir::new("wav");
        let path = dir.write("a.wav", &wav());
        tag_id3v2(
            &path,
            &crate::playback::gain_fixtures::replay_gain_items(
                "-6.40 dB", "0.500000", "-3.00 dB", "0.600000",
            ),
        );
        assert_eq!(read(&path), ALL);
    }

    #[test]
    fn a_wav_files_gains_are_read_whatever_the_case_of_their_names() {
        let dir = Dir::new("wav-case");
        let path = dir.write("a.wav", &wav());
        let mut tag = lofty::id3::v2::Id3v2Tag::new();
        tag.insert_user_text("replaygain_track_gain".to_owned(), "-6.40 dB".to_owned());
        tag.insert_user_text("ReplayGain_Album_Gain".to_owned(), "-3.00 dB".to_owned());
        tag.save_to_path(&path, WriteOptions::default()).unwrap();
        assert_eq!(
            read(&path),
            GainTags {
                track_gain: Some(-6.4),
                album_gain: Some(-3.0),
                ..GainTags::default()
            }
        );
    }
}
