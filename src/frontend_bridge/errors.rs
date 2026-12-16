// SPDX-License-Identifier: GPL-3.0-or-later

//! The errors the bridge shows the user, with what they concern.

use std::fmt;
use std::path::Path;
use std::sync::OnceLock;
use std::time::Duration;

/// What part of Ferrous an error concerns. The values are sent to the UI;
/// `BinaryBridgeCodec::ErrorCategory` in `ui/src/BinaryBridgeCodec.h` and
/// `ui/qml/logic/ErrorUtils.js` mirror them.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum ErrorCategory {
    /// The bridge, the UI, and the desktop.
    System = 0,
    /// Playing files, and the queue.
    Playback = 1,
    /// The library, its scans, and album art.
    Library = 2,
    /// The waveform and the spectrogram.
    Analysis = 3,
    /// Tag edits and renames.
    Tags = 4,
    /// Last.fm scrobbling.
    LastFm = 5,
    /// Saving the settings and the session.
    Settings = 6,
}

impl ErrorCategory {
    /// The category's name in the diagnostics log. `errorCategoryLogName`
    /// in `ui/src/BridgeClient.cpp` names the errors it reports the same way.
    #[must_use]
    pub fn log_name(self) -> &'static str {
        match self {
            Self::System => "system",
            Self::Playback => "playback",
            Self::Library => "library",
            Self::Analysis => "analysis",
            Self::Tags => "tags",
            Self::LastFm => "lastfm",
            Self::Settings => "settings",
        }
    }
}

/// How much an error matters. Sent to the UI as its value.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum ErrorSeverity {
    /// Ferrous worked around it, for example by skipping a file.
    Warning = 0,
    /// Something the user asked for did not happen.
    Error = 1,
}

/// Arguments for the catalog, alongside the diagnostic. The track is always
/// the error's subject. See BackendErrorText.cpp for the catalog entries.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[serde(tag = "code", rename_all = "camelCase")]
pub(crate) enum ErrorText {
    EndsEarly {
        frames: Option<&'static str>,
        at: String,
    },
    RefreshTags,
    PlaybackShutdown,
    PlaybackStopped,
    LibraryStopped,
    TagRefreshStopped {
        restarted: bool,
    },
    #[serde(untagged)]
    Playback(crate::playback::PlaybackErrorOutcome),
}

/// An error for the user.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BridgeError {
    pub category: ErrorCategory,
    pub severity: ErrorSeverity,
    /// The file or folder the error is about, if one; empty otherwise.
    pub subject: String,
    /// What went wrong, in a sentence that names no system error; Recent
    /// Issues shows its first sentence as the entry's title.
    pub message: String,
    pub(crate) text: Option<Box<ErrorText>>,
    /// The system's text for it, such as "failed to replace
    /// /path/settings.txt: Permission denied (os error 13)", which Recent
    /// Issues shows under the title in secondary ink; empty for none. The
    /// UI reads it for nothing else but a failed track's reason, which the
    /// file's rows in the queue and the library tell.
    pub detail: String,
    /// Whether `subject` is a track that failed to play, which the queue and
    /// the library mark unreadable, whatever the severity: a failed track
    /// that playback skipped is a warning, and a file that played but was
    /// not closed is an error that marks nothing.
    pub failed_to_play: bool,
}

impl BridgeError {
    /// An error of `category`.
    pub fn error(category: ErrorCategory, message: impl Into<String>) -> Self {
        Self {
            category,
            severity: ErrorSeverity::Error,
            subject: String::new(),
            message: message.into(),
            text: None,
            detail: String::new(),
            failed_to_play: false,
        }
    }

    /// A warning of `category`.
    pub fn warning(category: ErrorCategory, message: impl Into<String>) -> Self {
        Self {
            severity: ErrorSeverity::Warning,
            ..Self::error(category, message)
        }
    }

    #[must_use]
    pub(crate) fn translated(mut self, text: ErrorText) -> Self {
        self.text = Some(Box::new(text));
        self
    }

    /// The error, about `subject`.
    #[must_use]
    pub fn about(mut self, subject: impl Into<String>) -> Self {
        self.subject = subject.into();
        self
    }

    /// The error, with the system's text `detail`.
    #[must_use]
    pub fn with_detail(mut self, detail: impl Into<String>) -> Self {
        self.detail = detail.into();
        self
    }

    /// The message and the system's text together, as the log has them:
    /// "Settings couldn't be saved: failed to replace …". A message written
    /// as a sentence drops its full stop before the colon, so the line never
    /// reads "… playback stopped.: …".
    #[must_use]
    pub fn logged_message(&self) -> String {
        if self.detail.is_empty() {
            self.message.clone()
        } else {
            let message = self.message.strip_suffix('.').unwrap_or(&self.message);
            format!("{message}: {}", self.detail)
        }
    }
}

impl fmt::Display for BridgeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

/// Logs a warning about `category` to the diagnostics log only, for what the
/// user need not see in Recent Issues: a condition Ferrous recovers from by
/// itself, a retry, or a fallback that works. The UI copies standard error
/// to the log (`ConsoleTee`).
pub(crate) fn log_warning(category: ErrorCategory, message: &str) {
    log_only(category, "warning", message);
}

/// Logs `message` about `category` to the diagnostics log only, as
/// [`log_warning`] does, for news such as a recovery.
pub(crate) fn log_info(category: ErrorCategory, message: &str) {
    log_only(category, "info", message);
}

/// Whether `FERROUS_LOG=debug` asks for the debug lines of [`log_debug`].
/// Read once: the environment does not change while the app runs.
pub(crate) fn debug_logging() -> bool {
    static ENABLED: OnceLock<bool> = OnceLock::new();
    *ENABLED.get_or_init(|| {
        std::env::var("FERROUS_LOG").is_ok_and(|level| level.trim().eq_ignore_ascii_case("debug"))
    })
}

/// Logs the line `message` makes about `category`, only with
/// `FERROUS_LOG=debug`: details that would crowd the event trace that
/// [`log_info`] writes. `message` is called only then, so a caller pays for
/// no formatting otherwise.
pub(crate) fn log_debug(category: ErrorCategory, message: impl FnOnce() -> String) {
    if debug_logging() {
        log_only(category, "debug", &message());
    }
}

/// `path` as the log lines quote a path: in double quotes, with its quotes
/// and backslashes escaped, as `DiagnosticsLog::quotedPath` in the UI and
/// Rust's `{:?}` quote them, so that Copy Log Without Paths
/// (`DiagnosticsLog::withoutPaths`) can tell where it ends.
pub(crate) fn quoted_path(path: &Path) -> String {
    let shown = path.display().to_string();
    let mut quoted = String::with_capacity(shown.len() + 2);
    quoted.push('"');
    for c in shown.chars() {
        if c == '"' || c == '\\' {
            quoted.push('\\');
        }
        quoted.push(c);
    }
    quoted.push('"');
    quoted
}

/// A playback position or a duration as the log shows it: `m:ss.t`, with
/// hours when there are any.
pub(crate) fn log_position(position: Duration) -> String {
    let tenths = position.as_millis() / 100;
    let (hours, minutes, seconds, tenth) = (
        tenths / 36_000,
        tenths / 600 % 60,
        tenths / 10 % 60,
        tenths % 10,
    );
    if hours > 0 {
        format!("{hours}:{minutes:02}:{seconds:02}.{tenth}")
    } else {
        format!("{minutes}:{seconds:02}.{tenth}")
    }
}

/// Logs `error`, which could not reach Recent Issues, as
/// `BridgeClient::reportError` logs the errors it shows. An error that
/// reaches it is logged there, so only one line is written for each.
pub(crate) fn log_undelivered(error: &BridgeError) {
    let level = match error.severity {
        ErrorSeverity::Warning => "warning",
        ErrorSeverity::Error => "error",
    };
    let message = error.logged_message();
    if error.subject.is_empty() {
        log_only(error.category, level, &message);
    } else {
        log_only(
            error.category,
            level,
            &format!("{message} ({})", error.subject),
        );
    }
}

fn log_only(category: ErrorCategory, level: &str, message: &str) {
    // One line each: the log is read line by line.
    let message = message.replace('\n', "\\n").replace('\r', "\\r");
    let line = format!("[ferrous] [{}] {level}: {message}", category.log_name());
    eprintln!("{line}");
    #[cfg(test)]
    test_log::record(line);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_logged_sentence_drops_its_full_stop_before_the_detail() {
        let error = BridgeError::error(
            ErrorCategory::Playback,
            "Couldn't play “a.flac”; playback stopped.",
        )
        .with_detail("No valid frames found before end of stream");
        assert_eq!(
            error.logged_message(),
            "Couldn't play “a.flac”; playback stopped: No valid frames found before end of stream"
        );
        let plain = BridgeError::error(ErrorCategory::Settings, "Settings couldn't be saved")
            .with_detail("failed to replace");
        assert_eq!(
            plain.logged_message(),
            "Settings couldn't be saved: failed to replace"
        );
        let bare = BridgeError::error(ErrorCategory::Settings, "Settings couldn't be saved.");
        assert_eq!(bare.logged_message(), "Settings couldn't be saved.");
    }

    #[test]
    fn a_quoted_path_escapes_its_quotes_and_backslashes() {
        assert_eq!(
            quoted_path(Path::new("/fixture/library/Album \"Deluxe\" AC\\DC.flac")),
            r#""/fixture/library/Album \"Deluxe\" AC\\DC.flac""#
        );
        // As Rust's own debug strings quote it.
        let path = Path::new("/fixture/a \"b\" \\c");
        assert_eq!(
            quoted_path(path),
            format!("{:?}", path.display().to_string())
        );
    }
}

/// Tests that do not care about the category send system errors.
#[cfg(test)]
impl From<String> for BridgeError {
    fn from(message: String) -> Self {
        Self::error(ErrorCategory::System, message)
    }
}

#[cfg(test)]
impl From<&str> for BridgeError {
    fn from(message: &str) -> Self {
        Self::error(ErrorCategory::System, message)
    }
}

/// What [`log_warning`], [`log_info`] and [`log_debug`] wrote on this
/// thread, for tests
/// that log on their own thread.
#[cfg(test)]
pub(crate) mod test_log {
    use std::cell::RefCell;

    thread_local! {
        static LINES: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    }

    pub(super) fn record(line: String) {
        LINES.with(|lines| lines.borrow_mut().push(line));
    }

    /// Forgets the lines this thread logged so far.
    pub(crate) fn clear() {
        LINES.with(|lines| lines.borrow_mut().clear());
    }

    /// The lines this thread logged so far.
    pub(crate) fn all() -> Vec<String> {
        LINES.with(|lines| lines.borrow().clone())
    }

    /// The lines this thread logged so far that contain `needle`.
    pub(crate) fn lines_containing(needle: &str) -> Vec<String> {
        LINES.with(|lines| {
            lines
                .borrow()
                .iter()
                .filter(|line| line.contains(needle))
                .cloned()
                .collect()
        })
    }
}
