// SPDX-License-Identifier: GPL-3.0-or-later

//! Reversible keys for `SQLite` TEXT and the bridge's UTF-8 path fields.
//! Library paths are absolute, so a scheme cannot collide with a real
//! path. Keep ordinary paths (including literal percent escapes and U+FFFD)
//! unchanged. For non-UTF-8 paths use a percent-encoded file URL.
//! Escape the scheme itself for relative paths too.

use std::borrow::Cow;
use std::ffi::OsString;
use std::fmt::Write as _;
use std::os::unix::ffi::{OsStrExt, OsStringExt};
use std::path::{Path, PathBuf};

const PREFIX: &str = "file://";

pub(crate) fn path_key(path: &Path) -> Cow<'_, str> {
    match path.to_str() {
        Some(text) if !text.starts_with(PREFIX) => Cow::Borrowed(text),
        _ => Cow::Owned(encoded_key(path)),
    }
}

/// A Unicode folder can have both ordinary and byte-encoded descendants.
pub(crate) fn scope_keys(path: &Path) -> impl Iterator<Item = Cow<'_, str>> {
    path.to_str()
        .map(Cow::Borrowed)
        .into_iter()
        .chain(std::iter::once(Cow::Owned(encoded_key(path))))
}

fn encoded_key(path: &Path) -> String {
    let mut key = String::from(PREFIX);
    for &byte in path.as_os_str().as_bytes() {
        if byte.is_ascii_alphanumeric() || b"/-._~".contains(&byte) {
            key.push(char::from(byte));
        } else {
            let _ = write!(key, "%{byte:02X}");
        }
    }
    key
}

/// The last component of an encoded key, for lookup by file name.
pub(crate) fn encoded_name(name: &std::ffi::OsStr) -> String {
    encoded_key(Path::new(name)).split_off(PREFIX.len())
}

/// Labels and collation use the folder name, never the URL of its key.
pub(crate) fn path_label(key: &str) -> Cow<'_, str> {
    match native_path(key) {
        Cow::Borrowed(_) => Cow::Borrowed(key),
        Cow::Owned(path) => Cow::Owned(path.to_string_lossy().into_owned()),
    }
}

pub(crate) fn into_path(key: String) -> PathBuf {
    match native_path(&key) {
        Cow::Borrowed(_) => PathBuf::from(key),
        Cow::Owned(path) => path,
    }
}

pub(crate) fn native_path(key: &str) -> Cow<'_, Path> {
    let Some(encoded) = key.strip_prefix(PREFIX) else {
        return Cow::Borrowed(Path::new(key));
    };
    let mut parts = encoded.split('%');
    let mut bytes = parts.next().unwrap_or_default().as_bytes().to_vec();
    for part in parts {
        let Some((hex, tail)) = part.split_at_checked(2) else {
            return Cow::Borrowed(Path::new(key));
        };
        let Ok(byte) = u8::from_str_radix(hex, 16) else {
            return Cow::Borrowed(Path::new(key));
        };
        bytes.push(byte);
        bytes.extend_from_slice(tail.as_bytes());
    }
    Cow::Owned(PathBuf::from(OsString::from_vec(bytes)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::OsStr;

    #[test]
    fn literal_escapes_do_not_alias_native_bytes() {
        let raw = Path::new(OsStr::from_bytes(b"/music/100%/song\xff.flac"));
        let key = path_key(raw);
        assert_eq!(native_path(&key), raw);
        for literal in ["/music/100%/song%FF.flac", "/music/100%/song�.flac", &key] {
            let path = Path::new(literal);
            assert_ne!(path_key(path), key);
            assert_eq!(native_path(&path_key(path)), path);
        }
    }
}
