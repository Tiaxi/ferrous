// SPDX-License-Identifier: GPL-3.0-or-later

//! Standalone Ogg Vorbis recordings named .mogg. Some files with this
//! suffix wrap or encrypt the stream. Never search inside them for `OggS`.

use std::{
    fs::File,
    io::{self, Read},
    path::Path,
};

pub(crate) fn is_mogg(path: &Path) -> bool {
    path.extension()
        .is_some_and(|ext| ext.eq_ignore_ascii_case("mogg"))
}

/// Discovery runs on workers. A Vorbis stream starts with one 30-byte
/// identification packet alone on the first Ogg page (one lacing byte).
/// Leave the remaining headers and audio to the decoder.
pub(crate) fn supported(path: &Path) -> io::Result<bool> {
    if !is_mogg(path) {
        return Ok(true);
    }
    let mut header = [0; 58];
    if let Err(err) = File::open(path)?.read_exact(&mut header) {
        return if err.kind() == io::ErrorKind::UnexpectedEof {
            Ok(false)
        } else {
            Err(err)
        };
    }
    Ok(&header[..6] == b"OggS\x00\x02"
        && &header[26..39] == b"\x01\x1e\x01vorbis\0\0\0\0"
        && (1..=64).contains(&header[39])
        && header[40..44] != [0; 4]
        && header[57] & 1 == 1)
}

/// The import and scan summaries share this reason. `BridgeClient` supplies
/// its translated text, including in the problem shown for a library root.
pub(crate) const UNSUPPORTED: &str = "[unsupported-mogg]";
