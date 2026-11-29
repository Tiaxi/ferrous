// SPDX-License-Identifier: GPL-3.0-or-later

//! What Configure's Last.fm page tells about the service: a kind and its
//! values, which the UI puts in words. Nothing here is shown as it is but
//! the values that come from elsewhere: a track, a path, and the reason the
//! system, the keyring or Last.fm gave.

use std::fmt;
use std::path::PathBuf;
use std::time::Duration;

use serde::{Deserialize, Serialize};

/// The latest thing the service did or failed to do, for the page's
/// status line.
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub enum Status {
    /// Nothing to tell beyond the account line.
    #[default]
    None,
    /// The build has no Last.fm credentials.
    NotConfigured,
    /// Completing the connection was asked for when none was begun.
    NoPendingConnection,
    /// The keyring has no session key for the saved account.
    SessionKeyMissing,
    /// The keyring could not give the saved account's session key. The
    /// reason is empty when the keyring's own would name the account.
    SessionKeyUnreadable { reason: String },
    /// The session key Last.fm gave could not be stored in the keyring.
    SessionKeyNotSaved { reason: String },
    /// Disconnected, but the session key stays in the keyring.
    SessionKeyNotRemoved { reason: String },
    /// Last.fm took the track as now playing.
    NowPlaying { artist: String, title: String },
    /// A request failed; nothing waits for it.
    RequestFailed(RequestFailure),
    /// Last.fm refused a request for a reason that says nothing about the
    /// scrobbles it carried, which stay queued for the next flush.
    ScrobblesStayQueued(RequestFailure),
    /// A flush failed for a while; it is tried again after `delay`.
    Retrying {
        failure: RequestFailure,
        delay: Duration,
    },
    /// The account reached its daily scrobble limit; the flush is tried
    /// again after `delay`.
    DailyLimitReached { delay: Duration },
    /// Last.fm no longer accepts the session; reconnecting is needed.
    SessionExpired,
    /// A flush sent every queued scrobble.
    ScrobblesSent,
    /// A flush ended with `count` scrobbles Last.fm ignored for good, the
    /// first for `reason`.
    ScrobblesIgnored { count: usize, reason: IgnoredReason },
}

/// Sent to the UI as its value. `LastFmStatusKind` in
/// `ui/src/BinaryBridgeCodec.h` mirrors it, and refuses a packet with a kind
/// it does not know.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StatusKind {
    None = 0,
    NotConfigured = 1,
    NoPendingConnection = 2,
    SessionKeyMissing = 3,
    SessionKeyUnreadable = 4,
    SessionKeyNotSaved = 5,
    SessionKeyNotRemoved = 6,
    NowPlaying = 7,
    RequestFailed = 8,
    ScrobblesStayQueued = 9,
    Retrying = 10,
    DailyLimitReached = 11,
    SessionExpired = 12,
    ScrobblesSent = 13,
    ScrobblesIgnored = 14,
}

impl Status {
    #[must_use]
    pub fn kind(&self) -> StatusKind {
        match self {
            Self::None => StatusKind::None,
            Self::NotConfigured => StatusKind::NotConfigured,
            Self::NoPendingConnection => StatusKind::NoPendingConnection,
            Self::SessionKeyMissing => StatusKind::SessionKeyMissing,
            Self::SessionKeyUnreadable { .. } => StatusKind::SessionKeyUnreadable,
            Self::SessionKeyNotSaved { .. } => StatusKind::SessionKeyNotSaved,
            Self::SessionKeyNotRemoved { .. } => StatusKind::SessionKeyNotRemoved,
            Self::NowPlaying { .. } => StatusKind::NowPlaying,
            Self::RequestFailed(_) => StatusKind::RequestFailed,
            Self::ScrobblesStayQueued(_) => StatusKind::ScrobblesStayQueued,
            Self::Retrying { .. } => StatusKind::Retrying,
            Self::DailyLimitReached { .. } => StatusKind::DailyLimitReached,
            Self::SessionExpired => StatusKind::SessionExpired,
            Self::ScrobblesSent => StatusKind::ScrobblesSent,
            Self::ScrobblesIgnored { .. } => StatusKind::ScrobblesIgnored,
        }
    }
}

/// Why a request to Last.fm failed, with what the system or Last.fm said.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub enum RequestFailure {
    /// No reply came, for `reason`, such as a timeout.
    Unreachable { reason: String },
    /// An unsuccessful HTTP status without a Last.fm error.
    HttpError { status: u16 },
    /// Last.fm's own error code and message.
    ApiError { code: i64, message: String },
    /// A reply that is not what Last.fm sends, such as a captive portal's
    /// page. The log has what was wrong with it.
    InvalidReply,
    /// A reply whose body could not be read, for `reason`.
    UnreadableReply { status: u16, reason: String },
}

/// Sent to the UI as its value. `LastFmRequestFailure` in
/// `ui/src/BinaryBridgeCodec.h` mirrors it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RequestFailureKind {
    None = 0,
    Unreachable = 1,
    HttpError = 2,
    ApiError = 3,
    InvalidReply = 4,
    UnreadableReply = 5,
}

impl RequestFailure {
    #[must_use]
    pub fn kind(&self) -> RequestFailureKind {
        match self {
            Self::Unreachable { .. } => RequestFailureKind::Unreachable,
            Self::HttpError { .. } => RequestFailureKind::HttpError,
            Self::ApiError { .. } => RequestFailureKind::ApiError,
            Self::InvalidReply => RequestFailureKind::InvalidReply,
            Self::UnreadableReply { .. } => RequestFailureKind::UnreadableReply,
        }
    }

    /// The HTTP status or Last.fm's error code; 0 when there is none.
    #[must_use]
    pub fn code(&self) -> i64 {
        match self {
            Self::HttpError { status } | Self::UnreadableReply { status, .. } => i64::from(*status),
            Self::ApiError { code, .. } => *code,
            Self::Unreachable { .. } | Self::InvalidReply => 0,
        }
    }

    /// What the system or Last.fm said; empty when nothing did.
    #[must_use]
    pub fn reason(&self) -> &str {
        match self {
            Self::Unreachable { reason } | Self::UnreadableReply { reason, .. } => reason,
            Self::ApiError { message, .. } => message,
            Self::HttpError { .. } | Self::InvalidReply => "",
        }
    }
}

/// Why Last.fm ignored a scrobble or a now-playing update: its ignore code,
/// and the text it gave, empty if none.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct IgnoredReason {
    pub code: i64,
    pub text: String,
}

/// As the diagnostics log tells it: the text, or the code without one.
impl fmt::Display for IgnoredReason {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.text.is_empty() {
            write!(f, "ignore code {}", self.code)
        } else {
            f.write_str(&self.text)
        }
    }
}

/// Why the scrobbles saved at startup could not be read. It stays shown
/// for the session, before the status.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub enum QueueLoadProblem {
    /// The file was not a queue, and was moved aside to `kept_as`.
    MovedAside { kept_as: PathBuf },
    /// The file at `path` could not be read, for `reason`; new scrobbles
    /// stay in memory until it can.
    Unreadable { path: PathBuf, reason: String },
}

/// Sent to the UI as its value. `LastFmQueueLoadProblem` in
/// `ui/src/BinaryBridgeCodec.h` mirrors it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum QueueLoadProblemKind {
    None = 0,
    MovedAside = 1,
    Unreadable = 2,
}

impl QueueLoadProblem {
    #[must_use]
    pub fn kind(&self) -> QueueLoadProblemKind {
        match self {
            Self::MovedAside { .. } => QueueLoadProblemKind::MovedAside,
            Self::Unreadable { .. } => QueueLoadProblemKind::Unreadable,
        }
    }

    /// The message Recent Issues shows for it.
    #[must_use]
    pub(crate) fn message(&self) -> String {
        match self {
            Self::MovedAside { kept_as } => format!(
                "Saved scrobbles could not be read; the file was kept as {}.",
                kept_as.display()
            ),
            Self::Unreadable { path, reason } => format!(
                "Saved scrobbles in {} could not be read ({reason}). New scrobbles are kept in \
                 memory only; Ferrous tries to save them again when it quits.",
                path.display()
            ),
        }
    }
}

/// Why the queued scrobbles could not be saved to `path`: the system's
/// `reason`. Shown until a save succeeds.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct QueueSaveProblem {
    pub path: PathBuf,
    pub reason: String,
}

impl QueueSaveProblem {
    /// The message Recent Issues shows for it.
    #[must_use]
    pub(crate) fn message(&self) -> String {
        format!(
            "Pending scrobbles could not be saved to {} ({}).",
            self.path.display(),
            self.reason
        )
    }
}
