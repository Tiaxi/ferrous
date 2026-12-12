// SPDX-License-Identifier: GPL-3.0-or-later

//! Why a file Ferrous keeps for itself (the settings, the queue, Last.fm's
//! scrobbles) could not be saved, as a kind beside the system's own text,
//! and in which folder.
//!
//! The UI puts the kind in words and names the folder; it never reads
//! either from the text.
//! The text stays as the system gave it, for the log and for whoever needs
//! the exact error.

use std::io;
use std::path::{Path, PathBuf};

/// A failed save's cause, as the UI tells it. The values are sent to the UI;
/// `QuitSaveCause` in `ui/src/BinaryBridgeCodec.h` mirrors them, and
/// `BridgeClient::quitSaveFailureMap` names them for the UI.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum SaveCause {
    /// None the user can be told in plain words; the text says it.
    #[default]
    Other = 0,
    /// The system refused to write in the file's folder.
    Permission = 1,
    /// The file system is mounted read-only.
    ReadOnlyFileSystem = 2,
    /// The disk is full.
    NoSpace = 3,
    /// Last.fm was busy, possibly waiting for the network, and did not
    /// save its scrobbles in time.
    Busy = 4,
    /// A file Ferrous could not load at startup must be preserved.
    NotLoaded = 5,
}

impl SaveCause {
    /// The cause of a system error of `kind`.
    #[must_use]
    pub fn of(kind: io::ErrorKind) -> Self {
        match kind {
            io::ErrorKind::PermissionDenied => Self::Permission,
            io::ErrorKind::ReadOnlyFilesystem => Self::ReadOnlyFileSystem,
            io::ErrorKind::StorageFull => Self::NoSpace,
            _ => Self::Other,
        }
    }
}

/// A file that could not be saved: why, where, and the system's text for it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SaveProblem {
    pub cause: SaveCause,
    /// The folder the file could not be saved in, which is what the user
    /// may have to fix; `None` when no folder is to blame, such as when
    /// Last.fm was busy or the thread that saves had stopped.
    pub folder: Option<PathBuf>,
    /// What failed, in the system's words, such as "failed to replace
    /// /path/settings.ini: Permission denied (os error 13)"; empty when the
    /// cause says it all.
    pub detail: String,
}

impl SaveProblem {
    /// `detail`, caused by a system error of `kind`.
    #[must_use]
    pub fn io(kind: io::ErrorKind, detail: impl Into<String>) -> Self {
        Self {
            cause: SaveCause::of(kind),
            folder: None,
            detail: detail.into(),
        }
    }

    /// `detail`, of no cause the user can be told in plain words.
    #[must_use]
    pub fn other(detail: impl Into<String>) -> Self {
        Self {
            cause: SaveCause::Other,
            folder: None,
            detail: detail.into(),
        }
    }

    /// This problem, in the folder that holds `file`.
    #[must_use]
    pub fn saving(self, file: &Path) -> Self {
        Self {
            folder: file.parent().map(Path::to_path_buf),
            ..self
        }
    }

    /// This problem, in the folder that holds `file` or, while that folder
    /// is not there, in the nearest above it that is: the one it could not
    /// be made in. A file standing where a folder should be is not one.
    #[must_use]
    pub fn saving_in_nearest(self, file: &Path) -> Self {
        Self {
            folder: file.parent().map(|parent| {
                parent
                    .ancestors()
                    .find(|folder| folder.is_dir())
                    .unwrap_or(parent)
                    .to_path_buf()
            }),
            ..self
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn each_system_error_has_its_cause_or_none() {
        for (errno, cause) in [
            (libc::EACCES, SaveCause::Permission),
            (libc::EPERM, SaveCause::Permission),
            (libc::EROFS, SaveCause::ReadOnlyFileSystem),
            (libc::ENOSPC, SaveCause::NoSpace),
            // A quota is not the disk's space.
            (libc::EDQUOT, SaveCause::Other),
            (libc::EIO, SaveCause::Other),
            (libc::ENOENT, SaveCause::Other),
        ] {
            let error = io::Error::from_raw_os_error(errno);
            assert_eq!(SaveCause::of(error.kind()), cause, "{error}");
        }
    }

    #[test]
    fn a_problem_names_the_folder_of_the_file_it_could_not_save() {
        let problem = SaveProblem::io(io::ErrorKind::PermissionDenied, "denied");
        assert_eq!(problem.folder, None);
        let saving = problem.clone().saving(Path::new("/c/ferrous/settings.txt"));
        assert_eq!(saving.folder.as_deref(), Some(Path::new("/c/ferrous")));
        assert_eq!(
            (saving.cause, saving.detail),
            (problem.cause, problem.detail)
        );
        // A folder that is not there yet, under one that is.
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("src");
        assert_eq!(
            SaveProblem::other("x")
                .saving_in_nearest(&source.join("missing/deeper/settings.txt"))
                .folder,
            Some(source.clone())
        );
        assert_eq!(
            SaveProblem::other("x")
                .saving_in_nearest(&source.join("settings.txt"))
                .folder,
            Some(source)
        );
    }
}
