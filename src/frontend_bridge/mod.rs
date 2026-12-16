// SPDX-License-Identifier: GPL-3.0-or-later

use crate::analysis::{SpectrogramOutputRoute, SpectrogramStops};
use crate::path_key::{native_path, path_key};
use std::collections::{HashMap, HashSet, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use crossbeam_channel::{after, bounded, never, select, unbounded, Receiver, Sender, TrySendError};

use crate::analysis::{
    AnalysisCommand, AnalysisEngine, AnalysisEvent, AnalysisSnapshot, SpectrogramDisplayMode,
    SpectrogramViewMode, ANALYSIS_SHUTDOWN_TIMEOUT,
};
use crate::lastfm::{
    Command as LastFmCommand, Event as LastFmEvent, Handle as LastFmHandle,
    RuntimeState as LastFmRuntimeState, ShutdownOutcome as LastFmShutdownOutcome,
};
use crate::library::{
    IndexedTrack, LibraryCommand, LibraryEvent, LibraryService, LibrarySnapshot, LibraryStatus,
    TrackFileFingerprint, LIBRARY_SHUTDOWN_TIMEOUT,
};
use crate::metadata::{MetadataEvent, MetadataService, TrackMetadata};
use crate::playback::{
    AudioDevice, AudioOutput, PathRenames, PlaybackCommand, PlaybackEngine, PlaybackEvent,
    PlaybackSnapshot, PlaybackState, RepeatMode, ReplayGainSettings,
};
use crate::save_cause::{SaveCause, SaveProblem};
use crate::worker_thread::{spawn_joinable, JoinableThread};

mod commands;
mod config;
mod edit_refresh;
mod errors;
mod event_log;
mod events;
pub mod ffi;
mod imports;
mod keyboard_shortcuts;
mod library_alias;
mod library_index;
pub mod library_tree;
mod persist;
mod playlist_export;
mod queue;
mod queue_columns;
mod queue_relay;
mod queue_search;
mod queue_sync;
mod queue_undo;
mod queue_validation;
mod quit_failure;
mod search;
mod search_query;
mod search_suggest;
mod tree_worker;
mod window_layout;
mod workers;

use commands::{handle_bridge_command, sync_queue_details, BridgeCommandContext};
use config::{
    apply_session_restore, load_session_snapshot, load_settings_into, session_save_due,
    session_snapshot_for_state, SaveFailure, SessionSnapshot,
};
#[cfg(test)]
pub(crate) use errors::test_log;
use errors::ErrorText;
pub(crate) use errors::{
    log_debug, log_info, log_position, log_undelivered, log_warning, quoted_path,
};
pub use errors::{BridgeError, ErrorCategory, ErrorSeverity};
use events::{
    apply_library_events, drain_analysis_events, drain_apply_album_art_events,
    drain_metadata_events, drain_playback_events, finalize_lastfm_track, process_analysis_event,
    process_apply_album_art_event, process_lastfm_state, process_metadata_event,
    process_playback_event, scrobble_indicator, tick_lastfm_playback,
};
pub use keyboard_shortcuts::KeyboardShortcuts;
pub(crate) use library_alias::ResolvedFile;
pub use playlist_export::PlaylistSaveError;
pub use queue_columns::{QueueColumnSettings, QueueColumnWidths};
pub use queue_sync::{QueueEdit, QueueUpdate};
pub use queue_undo::{QueueUndoKind, QueueUndoRestored, QueueUndoState};
pub use quit_failure::QuitSaveFailure;
use quit_failure::QUIT_SAVE_REASONS_MAX;
pub(crate) use search::is_main_album_disc_section;
use search::{drain_search_results, process_search_results, SearchWorkerQuery};
pub use window_layout::{WindowGeometry, WindowLayout};
use workers::{spawn_apply_album_art_worker, spawn_lastfm_service, spawn_search_worker};

pub use queue_search::QueueSearchFrame;

#[cfg(feature = "profiling-logs")]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {
        eprintln!($($arg)*);
    };
}

#[cfg(not(feature = "profiling-logs"))]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {};
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum LibrarySortMode {
    #[default]
    Year,
    Title,
}

impl LibrarySortMode {
    #[must_use]
    pub fn from_i32(value: i32) -> Self {
        match value {
            1 => Self::Title,
            _ => Self::Year,
        }
    }

    #[must_use]
    pub fn to_i32(self) -> i32 {
        match self {
            Self::Year => 0,
            Self::Title => 1,
        }
    }
}

#[derive(Debug, Clone)]
pub enum BridgeCommand {
    RequestSnapshot,
    Playback(BridgePlaybackCommand),
    Queue(BridgeQueueCommand),
    /// A queue command from the UI with the queue revision its rows
    /// showed, so the bridge can carry its indices across later edits; see
    /// [`queue_sync::QueueSync::resolve`].
    QueueAt {
        revision: u64,
        command: BridgeQueueCommand,
    },
    /// The UI selected a row, as [`Self::QueueAt`] would, in the command it
    /// numbered `serial`. The next snapshot echoes the serial with the row
    /// the bridge has selected then, whatever became of this command.
    SelectQueueAt {
        revision: u64,
        serial: u64,
        selected: Option<usize>,
    },
    Library(BridgeLibraryCommand),
    Analysis(BridgeAnalysisCommand),
    Settings(BridgeSettingsCommand),
    /// Save the settings and the session now, and answer with
    /// [`BridgeEvent::StateSaved`], so the UI can close the window only once
    /// they are on disk, or tell the user they are not. The answer carries
    /// this request ID, so the UI can tell which of its attempts it settles.
    SaveState(u32),
    /// Export the queue as displayed, refusing a different revision.
    SaveQueueAsPlaylist {
        revision: u64,
        path: PathBuf,
    },
    /// Find in Queue: search the queue's rows for `query`, in the query
    /// numbered `seq`, and answer with [`BridgeEvent::QueueSearchResults`].
    /// An empty query finds nothing.
    QueueSearch {
        seq: u32,
        query: String,
    },
    Shutdown,
}

#[derive(Debug, Clone)]
pub enum BridgePlaybackCommand {
    SetPlaybackMarker {
        track_token: u64,
        position: Option<Duration>,
    },
    TogglePlayPause,
    Scrub(crate::playback::ScrubCommand),
    Play,
    Pause,
    Stop,
    Next,
    Previous,
    Seek(Duration),
    SetVolume(f32),
    SetRepeatMode(RepeatMode),
    SetShuffle(bool),
    SelectAudioTrack {
        track_token: u64,
        number: u32,
    },
    SetStopAfterCurrent {
        play_serial: u64,
        enabled: bool,
    },
    ToggleChannelMute(u8),
    ChannelLevels(crate::playback::ChannelLevelChange),
    ChannelPans(crate::playback::ChannelPanChange),
    SetMoggMode {
        track_token: u64,
        mode: crate::playback::MoggChannelMode,
    },
    SoloChannel(u8),
}

#[derive(Debug, Clone)]
pub enum BridgeQueueCommand {
    Replace {
        tracks: Vec<PathBuf>,
        autoplay: bool,
    },
    Append(Vec<PathBuf>),
    /// Append `tracks` and mark them to play next, after the rows marked
    /// already, as one change to undo. Into an empty queue, the tracks load
    /// as [`Self::Append`] loads them, and every row but the one the engine
    /// opens is marked.
    AppendPlayNext(Vec<PathBuf>),
    PlayAt(usize),
    /// Play the row as a jump to a track found in the queue, within the
    /// shuffle's round; see [`PlaybackCommand::JumpTo`].
    JumpTo(usize),
    Remove(usize),
    RemoveMany(Vec<usize>),
    Move {
        from: usize,
        to: usize,
    },
    /// Move the rows at these indices together, as `to` says. The rows
    /// keep their order, and one undo puts them all back.
    MoveRows {
        rows: Vec<usize>,
        to: RowsMove,
    },
    /// Insert `tracks` before row `at` of the queue at `revision`, which
    /// the bridge carries across the edits made since; after the last row
    /// when that row is gone.
    InsertAt {
        revision: u64,
        at: usize,
        tracks: Vec<PathBuf>,
    },
    Select(Option<usize>),
    Clear,
    /// Mark the rows to play next, or unmark them when every one is marked;
    /// see [`PlaybackCommand::TogglePlayNext`]. Not a change that can be
    /// undone, and the history stays.
    TogglePlayNext(Vec<usize>),
    /// Unmark every row marked to play next.
    ClearPlayNext,
    /// Undo the latest queue change, which the UI was offered under this
    /// ID; see [`queue_undo`].
    Undo(u64),
    /// Redo the queue change whose undo left the redo the UI was offered
    /// under this ID, the next to redo; see [`queue_undo`].
    Redo(u64),
}

/// Where [`BridgeQueueCommand::MoveRows`] moves its rows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RowsMove {
    /// Together, in their order, before the row now at this index, or
    /// after the last row when it is past it.
    Before(usize),
    /// Each run of rows one row up, keeping the gaps between runs; a run
    /// at the top stays.
    Up,
    /// Each run of rows one row down; a run at the bottom stays.
    Down,
}

/// A library row to queue, as [`BridgeLibraryCommand::QueueItems`] names it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum LibraryQueueItem {
    /// Tracks, files or folders, such as a track's or an album's paths.
    Paths(Vec<PathBuf>),
    /// Every track of the artist with this tree key or name.
    Artist(String),
    /// Every track under this library root.
    Root(String),
    /// Every track of the album with these tree keys or names, as
    /// [`BridgeLibraryCommand::AppendAlbumByKey`] finds it.
    Album { artist: String, album: String },
}

/// Where queued tracks go.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum QueuePlacement {
    Append,
    /// Replace the queue and start playing.
    Replace,
    /// Before row `at` of the queue at `revision`; see
    /// [`BridgeQueueCommand::InsertAt`].
    Insert {
        revision: u64,
        at: usize,
    },
    /// Append and mark to play next; see
    /// [`BridgeQueueCommand::AppendPlayNext`].
    PlayNext,
}

#[derive(Debug, Clone)]
pub enum BridgeLibraryCommand {
    ScanRoot(PathBuf),
    AddRoot {
        path: PathBuf,
        name: String,
    },
    RenameRoot {
        path: PathBuf,
        name: String,
    },
    RemoveRoot(PathBuf),
    RescanRoot(PathBuf),
    RescanAll,
    AddTrack(PathBuf),
    PlayTrack(PathBuf),
    ReplaceWithAlbum(Vec<PathBuf>),
    AppendAlbum(Vec<PathBuf>),
    ReplaceAlbumByKey {
        artist: String,
        album: String,
    },
    AppendAlbumByKey {
        artist: String,
        album: String,
    },
    ReplaceArtistByKey {
        artist: String,
    },
    AppendArtistByKey {
        artist: String,
    },
    ReplaceRootByPath {
        root: String,
    },
    AppendRootByPath {
        root: String,
    },
    ReplaceAllTracks,
    AppendAllTracks,
    /// Queue library rows, in order, as one change to the queue: replacing
    /// it with a selection is one change to undo.
    QueueItems {
        items: Vec<LibraryQueueItem>,
        placement: QueuePlacement,
    },
    ApplyAlbumArt {
        track_path: PathBuf,
        artwork_path: PathBuf,
        /// Opaque track and cover revision from the artwork search.
        artwork_revision: String,
    },
    ShowTrackInLibrary(PathBuf),
    SetNodeExpanded {
        key: String,
        expanded: bool,
    },
    SetViewState {
        selection_key: String,
        anchor_key: String,
        anchor_offset: f32,
    },
    SetSearchQuery {
        /// The artists, albums and tracks to show; see
        /// `search::SearchWorkerQuery::limits`.
        limits: [u32; 3],
        seq: u32,
        query: String,
    },
    RefreshEditedPaths(Vec<PathBuf>),
}

#[derive(Debug, Clone)]
pub enum BridgeAnalysisCommand {
    SetSpectralPlot(Option<crate::analysis::SpectralPair>),
    SetFftSize(usize),
    SetSpectrogramZoomLevel(f32),
    SetSpectrogramWidgetWidth(u32),
    SetSpectrogramActive(bool),
    /// Where the centered spectrogram of the track of `track_token` stays,
    /// centred on `center_seconds`, after the user moved it away from the
    /// playhead; `None` once it follows the playhead again. See
    /// [`crate::analysis::AnalysisCommand::SetSpectrogramViewAnchor`].
    SetSpectrogramViewAnchor {
        track_token: u64,
        center_seconds: Option<f64>,
    },
}

#[derive(Debug, Clone)]
pub enum BridgeSettingsCommand {
    LoadFromDisk,
    SaveToDisk,
    SetVolume(f32),
    SetAudioOutput(AudioOutput),
    /// How `ReplayGain` levels playback, which the engine applies from the
    /// next buffer it plays.
    SetReplayGain(ReplayGainSettings),
    /// Whether the status bar shows the gain `ReplayGain` applies, rather
    /// than only its format's tooltip.
    SetShowReplayGainInStatusBar(bool),
    SetFftSize(usize),
    /// Whether the spectrogram shows only the audible band of the track's
    /// rate family, up to 22.05 or 24 kHz, instead of up to Nyquist.
    SetSpectrogramFrequencyCap(bool),
    SetSpectrogramViewMode(SpectrogramViewMode),
    SetSpectrogramDisplayMode(SpectrogramDisplayMode),
    SetViewerFullscreenMode(ViewerFullscreenMode),
    SetPreventDisplaySleepInFullscreen(bool),
    /// Whether a viewer over the whole screen shows its title strip when
    /// the pointer moves.
    SetShowFullscreenTitleStrip(bool),
    /// Whether the spectrogram's default zoom stretches a track shorter
    /// than its view to the view's width.
    SetStretchShortTracks(bool),
    SetDbRange(f32),
    SetLogScale(bool),
    SetShowFps(bool),
    SetShowLevelMeter(bool),
    SetShowSpectrogramCrosshair(bool),
    SetShowSpectrogramScale(bool),
    SetShowFrequencyLegend(bool),
    SetSystemMediaControlsEnabled(bool),
    SetLibrarySortMode(LibrarySortMode),
    SetLastFmScrobblingEnabled(bool),
    SetChannelButtonsVisibility(u8),
    SetSpectrogramZoomEnabled(bool),
    SetLibraryWatchEnabled(bool),
    SetIncludeVideos(bool),
    SetWindowLayout(WindowLayout),
    /// The widths of the queue's columns the user resized; the others keep
    /// the UI's defaults. `generation` numbers the UI's requests, and the
    /// snapshots echo the latest one taken, so the UI can tell the widths
    /// it is still waiting for from older ones.
    SetQueueColumnWidths {
        widths: QueueColumnWidths,
        generation: u32,
    },
    /// The shortcuts of every action the user changed, which replace the
    /// ones kept; the others keep their defaults. They are saved at once.
    /// `generation` numbers the UI's requests, as for
    /// [`Self::SetQueueColumnWidths`].
    SetKeyboardShortcuts {
        shortcuts: KeyboardShortcuts,
        generation: u32,
    },
    BeginLastFmAuth,
    CompleteLastFmAuth,
    DisconnectLastFm,
    /// Pause or resume scrobbling until the app quits. A play that is
    /// playing at any point while paused is never scrobbled.
    SetLastFmScrobblingPaused(bool),
    /// Whether the status bar shows the scrobble progress indicator.
    SetLastFmShowScrobbleProgress(bool),
    /// Whether a track too short to scrobble is sent as now playing.
    SetLastFmNowPlayingShortTracks(bool),
    /// Whether a scrobble is sent once its play ends rather than as soon
    /// as the play qualifies.
    SetLastFmSendScrobblesAtPlayEnd(bool),
}

impl SpectrogramViewMode {
    #[must_use]
    pub fn from_i32(value: i32) -> Self {
        match value {
            1 => Self::PerChannel,
            _ => Self::Downmix,
        }
    }

    #[must_use]
    pub fn to_i32(self) -> i32 {
        match self {
            Self::Downmix => 0,
            Self::PerChannel => 1,
        }
    }

    fn parse_settings_value(raw: &str) -> Option<Self> {
        match raw.trim().to_ascii_lowercase().as_str() {
            "downmix" | "single" | "mono" | "0" => Some(Self::Downmix),
            "per_channel" | "per-channel" | "channels" | "1" => Some(Self::PerChannel),
            _ => None,
        }
    }

    fn settings_value(self) -> &'static str {
        match self {
            Self::Downmix => "downmix",
            Self::PerChannel => "per_channel",
        }
    }
}

impl SpectrogramDisplayMode {
    #[must_use]
    pub fn parse_settings_value(raw: &str) -> Option<Self> {
        match raw.trim().to_ascii_lowercase().as_str() {
            "rolling" | "0" => Some(Self::Rolling),
            "centered" | "centred" | "1" => Some(Self::Centered),
            _ => None,
        }
    }

    fn settings_value(self) -> &'static str {
        match self {
            Self::Rolling => "rolling",
            Self::Centered => "centered",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ViewerFullscreenMode {
    WithinWindow,
    WholeScreen,
}

impl ViewerFullscreenMode {
    #[must_use]
    pub fn from_i32(value: i32) -> Self {
        match value {
            1 => Self::WholeScreen,
            _ => Self::WithinWindow,
        }
    }

    #[must_use]
    pub fn to_i32(self) -> i32 {
        match self {
            Self::WithinWindow => 0,
            Self::WholeScreen => 1,
        }
    }

    fn parse_settings_value(raw: &str) -> Option<Self> {
        match raw.trim() {
            "within_window" => Some(Self::WithinWindow),
            "whole_screen" => Some(Self::WholeScreen),
            _ => None,
        }
    }

    fn settings_value(self) -> &'static str {
        match self {
            Self::WithinWindow => "within_window",
            Self::WholeScreen => "whole_screen",
        }
    }
}

#[derive(Debug, Clone)]
pub enum BridgeEvent {
    Snapshot(Box<BridgeSnapshot>),
    SearchResults(Box<BridgeSearchResultsFrame>),
    /// The rows a [`BridgeCommand::QueueSearch`] found.
    QueueSearchResults(QueueSearchFrame),
    PlaylistSaved(Result<(), PlaylistSaveError>),
    PrecomputedSpectrogramChunk(crate::analysis::PrecomputedSpectrogramChunk),
    Error(BridgeError),
    Stopped,
    /// The bridge stopped without being asked to, for this reason.
    Failed(String),
    /// The answer to [`BridgeCommand::SaveState`] with that request ID: what
    /// to show the user if a save failed.
    StateSaved {
        request_id: u32,
        result: Result<(), QuitSaveFailure>,
    },
    /// The window layout saved in the settings, sent once at startup, for
    /// the UI to show the window with, the widths of the queue's columns,
    /// so that the queue opens with them, and the changed keyboard
    /// shortcuts, so that no default one works before the first snapshot.
    WindowLayout {
        layout: WindowLayout,
        queue_columns: QueueColumnWidths,
        keyboard_shortcuts: KeyboardShortcuts,
    },
}

#[derive(Debug, Clone)]
pub struct BridgeSearchResultsFrame {
    pub seq: u32,
    pub totals: [u32; 3],
    pub rows: Vec<BridgeSearchResultRow>,
    /// When the query found nothing: a spelling correction of it that finds
    /// something, or empty.
    pub suggestion: String,
    /// The rows of the query `seq`, answered before, searched again
    /// because the library changed (#1045).
    pub refresh: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BridgeSearchResultRowType {
    Artist = 1,
    Album = 2,
    Track = 3,
}

#[derive(Debug, Clone)]
pub struct BridgeSearchResultRow {
    pub match_detail: String,
    pub row_type: BridgeSearchResultRowType,
    pub score: f32,
    pub year: Option<i32>,
    pub track_number: Option<u32>,
    pub count: u32,
    pub length_seconds: Option<f32>,
    pub label: String,
    pub artist: String,
    pub album: String,
    pub root_label: String,
    pub genre: String,
    pub cover_path: String,
    /// See [`crate::library::LibraryTrack::cover_stamp`].
    pub cover_stamp: u64,
    pub artist_key: String,
    pub album_key: String,
    pub section_key: String,
    pub track_key: String,
    pub track_path: String,
}

#[derive(Debug, Clone)]
pub struct BridgeSnapshot {
    pub audio_devices: Arc<[AudioDevice]>,
    pub playback: PlaybackSnapshot,
    /// Advances whenever a play starts, also when the same file plays
    /// again or a stopped track plays again.
    pub play_serial: u64,
    pub analysis: AnalysisSnapshot,
    pub metadata: TrackMetadata,
    pub library: Arc<LibrarySnapshot>,
    pub library_status: LibraryStatus,
    pub(crate) queue_details: Arc<HashMap<PathBuf, IndexedTrack>>,
    pub(crate) audio_lengths: Arc<HashMap<usize, Duration>>,
    pub library_artist_count: usize,
    pub library_album_count: usize,
    /// The tracks of each library root.
    pub library_root_track_counts: Arc<HashMap<PathBuf, usize>>,
    pub library_expanded_keys: Vec<String>,
    pub library_view_selection_key: String,
    pub library_view_anchor_key: String,
    pub library_view_anchor_offset: f32,
    pub library_reveal_generation: u32,
    /// The keys of the library tree rows that hold the track `metadata`
    /// describes, outermost first; empty when the library does not have
    /// it. They follow the tree's own grouping, so the UI can mark a
    /// collapsed row that holds the playing track.
    pub now_playing_tree_keys: Vec<String>,
    /// The path the library holds the track `metadata` describes under,
    /// which differs from the track's own path when one of them goes
    /// through a link; empty when the library does not have the track.
    pub now_playing_library_path: String,
    pub pre_built_tree_bytes: Option<Arc<Vec<u8>>>,
    pub queue_len: usize,
    pub queue_revision: u64,
    /// The queue's changes since the previous snapshot, if any.
    pub queue_update: Option<QueueUpdate>,
    pub selected_queue_index: Option<usize>,
    /// The serial of the last selection command handled; see
    /// [`BridgeCommand::SelectQueueAt`].
    pub queue_selection_serial: u64,
    /// The queue change the UI can undo, and the rows the latest undo
    /// brought back.
    pub queue_undo: QueueUndoState,
    pub settings: BridgeSettings,
    /// The generation of the latest queue column widths the UI sent; see
    /// [`BridgeSettingsCommand::SetQueueColumnWidths`].
    pub queue_column_widths_generation: u32,
    /// The generation of the latest keyboard shortcuts the UI sent; see
    /// [`BridgeSettingsCommand::SetKeyboardShortcuts`].
    pub keyboard_shortcuts_generation: u32,
    /// How many volume requests from the UI the bridge has taken: a
    /// `SetVolume` command, of playback or of the settings. The UI shows a
    /// volume it asked for at once, and takes the snapshot's again once the
    /// bridge has taken all it sent, so that a snapshot built before then
    /// does not show the volume from before a request for a moment.
    pub volume_requests_taken: u64,
    pub lastfm: LastFmRuntimeState,
    /// Whether scrobbling is paused for this run of the app.
    pub lastfm_scrobbling_paused: bool,
    pub scrobble_indicator: ScrobbleIndicator,
}

/// What the scrobble progress indicator shows for the current play.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ScrobbleIndicatorState {
    /// Nothing is playing.
    #[default]
    Idle,
    /// Listening towards the scrobble point.
    Listening,
    /// The play reached the scrobble point; Last.fm has not answered yet.
    Sending,
    Accepted,
    /// Last.fm ignored the scrobble, or refused the request.
    Failed,
    /// Last.fm could not be reached; the scrobble is queued.
    Waiting,
    /// The play cannot be scrobbled; see [`ScrobbleIneligibility`].
    Ineligible,
    /// Scrobbling was paused during the play or the account was disconnected
    /// after the play qualified.
    Skipped,
    /// The play reached the scrobble point; the scrobble is queued and is
    /// sent once the play ends.
    Queued,
}

impl ScrobbleIndicatorState {
    #[must_use]
    pub fn code(self) -> u8 {
        match self {
            Self::Idle => 0,
            Self::Listening => 1,
            Self::Sending => 2,
            Self::Accepted => 3,
            Self::Failed => 4,
            Self::Waiting => 5,
            Self::Ineligible => 6,
            Self::Skipped => 7,
            Self::Queued => 8,
        }
    }
}

/// Why a play cannot be scrobbled.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ScrobbleIneligibility {
    #[default]
    None,
    /// 30 seconds or shorter.
    TooShort,
    /// Without an artist or a title.
    MissingTags,
    /// The play ended, by the end of the track or a stop, before the
    /// listening reached the scrobble point. Shown only while playback is
    /// stopped after it: a seek never decides it, as the scrobble rule
    /// counts only the listened time.
    EndedEarly,
}

impl ScrobbleIneligibility {
    #[must_use]
    pub fn code(self) -> u8 {
        match self {
            Self::None => 0,
            Self::TooShort => 1,
            Self::MissingTags => 2,
            Self::EndedEarly => 3,
        }
    }
}

/// The scrobble progress of the current play, as the scrobbler counts it:
/// time listened, which seeks do not advance and pauses hold.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct ScrobbleIndicator {
    pub state: ScrobbleIndicatorState,
    pub ineligibility: ScrobbleIneligibility,
    pub listened_ms: u32,
    /// The scrobble point; 0 while the track's length is unknown.
    pub threshold_ms: u32,
    /// Why the scrobble is waiting or failed, for the user.
    pub message: String,
}

impl ScrobbleIndicator {
    /// Whether `other` shows the same, but for the listened time, which
    /// heartbeat snapshots carry.
    fn same_but_listened(&self, other: &Self) -> bool {
        self.state == other.state
            && self.ineligibility == other.ineligibility
            && self.threshold_ms == other.threshold_ms
            && self.message == other.message
    }
}

// Settings struct with individual toggle fields — not a state machine.
#[allow(clippy::struct_excessive_bools)]
#[derive(Debug, Clone)]
pub struct BridgeDisplaySettings {
    pub log_scale: bool,
    pub show_fps: bool,
    pub show_level_meter: bool,
    pub prevent_display_sleep_in_fullscreen: bool,
    /// Whether a viewer over the whole screen shows its title strip when
    /// the pointer moves.
    pub show_fullscreen_title_strip: bool,
    pub show_spectrogram_crosshair: bool,
    pub show_spectrogram_scale: bool,
    pub show_frequency_legend: bool,
    pub channel_buttons_visibility: u8,
    pub spectrogram_zoom_enabled: bool,
    /// Whether the spectrogram shows only the audible band of the track's
    /// rate family (22.05 kHz for the 44.1 kHz family, 24 kHz otherwise).
    pub spectrogram_frequency_cap: bool,
    /// Whether the spectrogram's default zoom (the initial view and Reset
    /// Zoom) stretches a track shorter than the view to its width.
    pub stretch_short_tracks: bool,
}

// Settings struct with individual toggle fields — not a state machine.
#[allow(clippy::struct_excessive_bools)]
#[derive(Debug, Clone)]
pub struct BridgeIntegrationSettings {
    pub system_media_controls_enabled: bool,
    pub lastfm_scrobbling_enabled: bool,
    pub lastfm_username: String,
    /// Whether the status bar shows the scrobble progress indicator.
    pub lastfm_show_scrobble_progress: bool,
    /// Whether a track too short to scrobble is sent to Last.fm as now
    /// playing. Off, a track is sent once its length is known and long
    /// enough to scrobble.
    pub lastfm_now_playing_short_tracks: bool,
    /// Whether a scrobble is sent to Last.fm only once its play ends: the
    /// track ends, another starts or playback stops. Either way it is
    /// queued and saved as soon as the play qualifies.
    pub lastfm_send_scrobbles_at_play_end: bool,
}

#[derive(Debug, Clone)]
pub struct BridgeSettings {
    pub audio_output: AudioOutput,
    /// Volume level on the cubic scale; see [`crate::playback::volume_level_to_gain`].
    pub volume: f32,
    pub replay_gain: ReplayGainSettings,
    /// Whether the status bar shows the gain `ReplayGain` applies, rather
    /// than only its format's tooltip. Only the UI uses it.
    pub show_replay_gain_in_status_bar: bool,
    pub fft_size: usize,
    pub spectrogram_view_mode: SpectrogramViewMode,
    pub spectrogram_display_mode: SpectrogramDisplayMode,
    pub viewer_fullscreen_mode: ViewerFullscreenMode,
    pub db_range: f32,
    pub display: BridgeDisplaySettings,
    pub library_sort_mode: LibrarySortMode,
    /// Whether the library watches its roots for changes, and rescans them
    /// at startup.
    pub library_watch_enabled: bool,
    pub include_videos: bool,
    pub integrations: BridgeIntegrationSettings,
    /// The main window's layout, which only the UI uses.
    pub window: WindowLayout,
    /// The widths of the queue's columns the user resized, which only the
    /// UI uses.
    pub queue_columns: QueueColumnSettings,
    /// The keyboard shortcuts the user changed, which only the UI uses.
    pub keyboard_shortcuts: KeyboardShortcuts,
    /// Lines of the settings file with keys this build does not know, such
    /// as a newer build's, kept as they were.
    pub unknown_lines: Vec<String>,
}

impl Default for BridgeSettings {
    fn default() -> Self {
        let show_fps = std::env::var_os("FERROUS_UI_SHOW_FPS").is_some()
            || std::env::var_os("FERROUS_PROFILE_UI").is_some()
            || std::env::var_os("FERROUS_PROFILE").is_some();
        Self {
            volume: 1.0,
            audio_output: AudioOutput::default(),
            replay_gain: ReplayGainSettings::default(),
            show_replay_gain_in_status_bar: true,
            fft_size: 8192,
            spectrogram_view_mode: SpectrogramViewMode::Downmix,
            spectrogram_display_mode: SpectrogramDisplayMode::Rolling,
            viewer_fullscreen_mode: ViewerFullscreenMode::WithinWindow,
            db_range: 132.0,
            display: BridgeDisplaySettings {
                log_scale: false,
                show_fps,
                // Off for a new install. A settings file of a build that
                // turned it on by default keeps it on; see
                // `config::parse_settings_text`.
                show_level_meter: false,
                prevent_display_sleep_in_fullscreen: true,
                // Off for a new install: the corner plate keeps the
                // viewer's controls clear of the plot's top edge. A settings
                // file that has it keeps its value.
                show_fullscreen_title_strip: false,
                show_spectrogram_crosshair: false,
                show_spectrogram_scale: false,
                show_frequency_legend: true,
                channel_buttons_visibility: 1,
                spectrogram_zoom_enabled: true,
                spectrogram_frequency_cap: false,
                stretch_short_tracks: true,
            },
            library_sort_mode: LibrarySortMode::Year,
            library_watch_enabled: true,
            include_videos: false,
            integrations: BridgeIntegrationSettings {
                system_media_controls_enabled: true,
                lastfm_scrobbling_enabled: false,
                lastfm_username: String::new(),
                lastfm_show_scrobble_progress: true,
                lastfm_now_playing_short_tracks: true,
                lastfm_send_scrobbles_at_play_end: false,
            },
            window: WindowLayout::default(),
            queue_columns: QueueColumnSettings::default(),
            keyboard_shortcuts: KeyboardShortcuts::default(),
            unknown_lines: Vec::new(),
        }
    }
}

/// Only the bridge changes these preferences. Save the latest choices
/// even if playback is still reporting an earlier command at quit.
#[derive(Debug, Clone, Default)]
struct PlaybackPreferences {
    repeat_mode: RepeatMode,
    shuffle_enabled: bool,
}

#[derive(Debug, Clone, Default)]
pub(super) struct BridgeState {
    audio_devices: Arc<[AudioDevice]>,
    queue_detail_generation: u64,
    queue_detail_validation_requested: bool,
    playback: PlaybackSnapshot,
    playback_preferences: PlaybackPreferences,
    analysis: AnalysisSnapshot,
    metadata: TrackMetadata,
    library: Arc<LibrarySnapshot>,
    library_status: LibraryStatus,
    /// Finds `library`'s tracks by path.
    library_index: library_index::LibraryPathIndex,
    /// The library's paths for paths it holds its files under another
    /// spelling of; see [`library_alias`].
    library_aliases: library_alias::LibraryAliases,
    /// The path Show in Library was asked for, while the library's path for
    /// it is being found.
    pending_reveal: Option<PathBuf>,
    /// Paths whose tracks the bridge changed itself, from what other
    /// workers read. The library worker reads their rows again, so that a
    /// change applied after a newer one is corrected.
    library_rows_to_read: Vec<PathBuf>,
    queue_details: Arc<HashMap<PathBuf, IndexedTrack>>,
    queue_detail_fingerprints: HashMap<PathBuf, TrackFileFingerprint>,
    library_artist_count: usize,
    library_album_count: usize,
    library_root_track_counts: Arc<HashMap<PathBuf, usize>>,
    pre_built_tree_bytes: Arc<Vec<u8>>,
    /// See [`events::PlayingFileRead`].
    playing_file_read: Option<events::PlayingFileRead>,
    expanded_keys: HashSet<String>,
    library_view_selection_key: String,
    library_view_anchor_key: String,
    library_view_anchor_offset: f32,
    library_reveal_generation: u32,
    queue: Vec<PathBuf>,
    queue_sync: queue_sync::QueueSync,
    queue_undo: queue_undo::QueueUndo,
    /// The row of the engine's current track as it last reported one, with
    /// the queue revision then. A stopped engine reports the track but no
    /// row, so this tells which of its rows it is.
    last_current_row: Option<(u64, usize)>,
    selected_queue_index: Option<usize>,
    settings: BridgeSettings,
    /// See [`BridgeSnapshot::queue_column_widths_generation`].
    queue_column_widths_generation: u32,
    /// See [`BridgeSnapshot::keyboard_shortcuts_generation`].
    keyboard_shortcuts_generation: u32,
    /// See [`BridgeSnapshot::volume_requests_taken`].
    volume_requests_taken: u64,
    lastfm: LastFmRuntimeState,
    /// Whether scrobbling is paused. Never saved: a restart resumes it.
    lastfm_scrobbling_paused: bool,
    scrobble_indicator: ScrobbleIndicator,
    pending_search_results: Option<BridgeSearchResultsFrame>,
    pending_waveform_track: Option<PendingWaveformTrack>,
    analysis_track_token: u64,
    last_track_change: TrackChangeMarker,
    /// Set when the restored session asked playback for its track, until
    /// the track changes: the change is the restore, for the log.
    restored_track_pending: bool,
    /// Advances whenever a play starts: on every track change, also one that
    /// plays the same file again, and when a stopped track plays again,
    /// which keeps its `track_token`. The UI tells a new play from a
    /// continuing one by it; a seek, a pause or a queue edit that keeps the
    /// playing track leaves it as it is.
    play_serial: u64,
    /// Renames sent to the playback engine that it has not acknowledged.
    /// Events it sent before the acknowledgement still carry the old paths.
    unacknowledged_engine_renames: VecDeque<Arc<PathRenames>>,
    /// Number of `SetVolume` commands sent to the playback engine; see
    /// [`PlaybackEvent::OutsideVolume`].
    volume_commands_sent: u64,
    /// The commands that edit the queue's rows or marks sent to the engine
    /// before its events are taken; see [`PlaybackSnapshot::queue_commands`].
    engine_queue_commands_sent: u64,
    /// Keys of the restored session file that this build does not know,
    /// saved again as they were.
    session_unknown_keys: serde_json::Map<String, serde_json::Value>,
}

/// The most recent `TrackChanged` event. The generation advances on every
/// event, including one that restarts the current path, so consumers can
/// tell a new play of a track from a continuing one.
#[derive(Debug, Clone, Default)]
struct TrackChangeMarker {
    generation: u64,
    path: Option<PathBuf>,
    /// The event's `track_token`, which playback's snapshots carry from
    /// then on.
    track_token: u64,
}

#[derive(Debug, Clone, Default)]
struct LastFmPlaybackTracker {
    active_path: Option<PathBuf>,
    /// `TrackChangeMarker::generation` when this play started.
    track_change_generation: u64,
    /// `BridgeState::play_serial` when this play started, which tells a
    /// stopped track played again even when the tracker never saw it stop.
    play_serial: u64,
    artist: String,
    track: String,
    album: String,
    track_number: Option<u32>,
    /// The library last found to have no number for the track.
    library_without_track_number: std::sync::Weak<LibrarySnapshot>,
    duration_seconds: Option<u32>,
    started_at_utc: Option<i64>,
    listened_duration: Duration,
    counted_scrub: Duration,
    last_listen_tick: Option<Instant>,
    now_playing_sent: bool,
    scrobble: PlayScrobble,
    /// Whether the play's scrobble is queued but held until the play ends;
    /// see [`crate::lastfm::Command::QueueHeldScrobble`].
    scrobble_held: bool,
    /// Whether the current track's metadata has been read.
    metadata_seen: bool,
    /// The last play, when it ended before its scrobble point, until
    /// playback plays again; see [`ScrobbleIneligibility::EndedEarly`].
    ended_early: Option<EndedEarlyPlay>,
}

/// A play that ended before its scrobble point, as it stood then.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct EndedEarlyPlay {
    listened_duration: Duration,
    threshold_seconds: u32,
}

impl LastFmPlaybackTracker {
    fn scrobble_queued(&self) -> bool {
        matches!(self.scrobble, PlayScrobble::Queued(_))
    }
}

/// What became of a play's scrobble.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
enum PlayScrobble {
    /// Counting the time listened towards the scrobble point.
    #[default]
    Counting,
    /// Sent to Last.fm, with its ordinal from [`LastFmHandle::queue_scrobble`]
    /// unless the service had stopped.
    Queued(Option<u64>),
    /// Scrobbling was paused during the play or disconnecting cleared its
    /// scrobble. Never queue it again.
    Skipped,
}

#[derive(Debug, Clone)]
struct PendingWaveformTrack {
    path: PathBuf,
    reset_spectrogram: bool,
    track_token: u64,
}

#[derive(Debug, Clone)]
pub(super) struct ApplyAlbumArtRequest {
    pub(super) track_path: PathBuf,
    pub(super) artwork_path: PathBuf,
    pub(super) artwork_revision: String,
}

#[derive(Debug, Clone)]
pub(super) struct ApplyAlbumArtEvent {
    pub(super) track_path: PathBuf,
    pub(super) indexed_by_path: HashMap<PathBuf, IndexedTrack>,
    /// The state of each file in `indexed_by_path` once its art was applied.
    pub(super) fingerprints: HashMap<PathBuf, TrackFileFingerprint>,
    pub(super) error: Option<String>,
}

impl BridgeState {
    /// Apply `changes` to a copy of the library, which shares the tracks it
    /// keeps and keeps them in the database's order, and keep the path
    /// index for it.
    fn apply_library_changes(
        &mut self,
        changes: &crate::library::LibraryChanges,
    ) -> crate::library::AppliedChanges {
        #[cfg(test)]
        events::test_hooks::LIBRARY_COPIES.with(|copies| copies.set(copies.get() + 1));
        let previous = Arc::clone(&self.library);
        let mut next = (*previous).clone();
        let applied = next.apply_changes(changes, |path| {
            self.library_index.positions(&previous, path)
        });
        if applied.changed {
            self.library = Arc::new(next);
            self.library_index
                .follow(&previous, &self.library, &applied);
        }
        applied
    }

    /// Have the UI compare its queue rows with the queue's details, which
    /// may have changed.
    fn refresh_queue_rows(&mut self) {
        if !self.queue.is_empty() {
            self.queue_sync.record(QueueEdit::Refresh, self.queue.len());
        }
    }

    /// The path the library holds the track `metadata` describes under, if
    /// it has the track; see [`BridgeSnapshot::now_playing_library_path`].
    fn now_playing_library_path(&self) -> Option<&Path> {
        let path = native_path(self.metadata.source_path.as_deref()?);
        self.library_aliases
            .library_path(&self.library_index, &self.library, &path)
    }

    /// See [`BridgeSnapshot::now_playing_tree_keys`]: a lookup in the
    /// library's path index and a few keys.
    fn now_playing_tree_keys(&self) -> Vec<String> {
        self.now_playing_library_path()
            .and_then(|path| self.library_index.position(&self.library, path))
            .map(|position| {
                library_tree::track_ancestor_keys(
                    &self.library.roots,
                    &self.library.tracks[position],
                )
            })
            .unwrap_or_default()
    }

    /// The paths the library's own paths are still to be found for: the
    /// playing track's and the one Show in Library was asked for, unless
    /// the library holds them as spelled or the alias worker answered for
    /// them in this library.
    fn paths_to_find_in_library(&self) -> Vec<PathBuf> {
        let mut paths = Vec::new();
        let playing = self.metadata.source_path.as_deref().map(native_path);
        for path in playing
            .as_deref()
            .into_iter()
            .chain(self.pending_reveal.as_deref())
        {
            if !self.library_index.contains(&self.library, path)
                && !self.library_aliases.is_settled(&self.library, path)
                && !paths.iter().any(|known: &PathBuf| known == path)
            {
                paths.push(path.to_path_buf());
            }
        }
        paths
    }

    fn snapshot(&self, include_tree: bool) -> BridgeSnapshot {
        let mut metadata = metadata_for_snapshot(&self.metadata);
        metadata.current_bitrate_kbps = self
            .metadata
            .displayed_bitrate_kbps(self.playback.position.as_secs_f64());
        // The keys are only sent with a tree.
        let library_expanded_keys = if include_tree {
            let mut keys = self.expanded_keys.iter().cloned().collect::<Vec<_>>();
            keys.sort_unstable();
            keys
        } else {
            Vec::new()
        };
        BridgeSnapshot {
            audio_devices: self.audio_devices.clone(),
            // The marks the engine reported, carried across the edits the
            // bridge made since, so they fit the rows the snapshot carries.
            playback: PlaybackSnapshot {
                play_next: self.queue_sync.play_next(),
                ..self.playback.clone()
            },
            play_serial: self.play_serial,
            analysis: self.analysis.clone(),
            metadata,
            library: self.library.clone(),
            library_status: self.library_status.clone(),
            queue_details: self.queue_details.clone(),
            audio_lengths: Arc::clone(&self.queue_sync.audio_lengths),
            library_artist_count: self.library_artist_count,
            library_album_count: self.library_album_count,
            library_root_track_counts: Arc::clone(&self.library_root_track_counts),
            library_expanded_keys,
            library_view_selection_key: self.library_view_selection_key.clone(),
            library_view_anchor_key: self.library_view_anchor_key.clone(),
            library_view_anchor_offset: self.library_view_anchor_offset,
            library_reveal_generation: self.library_reveal_generation,
            now_playing_library_path: self
                .now_playing_library_path()
                .map(|path| path_key(path).into_owned())
                .unwrap_or_default(),
            now_playing_tree_keys: self.now_playing_tree_keys(),
            pre_built_tree_bytes: if include_tree {
                Some(self.pre_built_tree_bytes.clone())
            } else {
                None
            },
            queue_len: self.queue.len(),
            queue_revision: self.queue_sync.revision(),
            queue_update: self
                .queue_sync
                .update(&self.queue, self.selected_queue_index),
            selected_queue_index: self.selected_queue_index,
            queue_selection_serial: self.queue_sync.selection_serial(),
            queue_undo: self.queue_undo.state(),
            settings: self.settings.clone(),
            queue_column_widths_generation: self.queue_column_widths_generation,
            keyboard_shortcuts_generation: self.keyboard_shortcuts_generation,
            volume_requests_taken: self.volume_requests_taken,
            lastfm: self.lastfm.clone(),
            lastfm_scrobbling_paused: self.lastfm_scrobbling_paused,
            scrobble_indicator: self.scrobble_indicator.clone(),
        }
    }
}

fn metadata_for_snapshot(metadata: &TrackMetadata) -> TrackMetadata {
    TrackMetadata {
        video_token: metadata.video_token,
        video_duration: metadata.video_duration,
        audio_tracks: metadata.audio_tracks.clone(),
        source_path: metadata.source_path.clone(),
        title: metadata.title.clone(),
        artist: metadata.artist.clone(),
        album: metadata.album.clone(),
        album_artist: metadata.album_artist.clone(),
        genre: metadata.genre.clone(),
        year: metadata.year,
        track_number: metadata.track_number,
        track_total: metadata.track_total,
        sample_rate_hz: metadata.sample_rate_hz,
        bitrate_kbps: metadata.bitrate_kbps,
        channels: metadata.channels,
        channel_labels: metadata.channel_labels.clone(),
        bit_depth: metadata.bit_depth,
        format_label: metadata.format_label.clone(),
        current_bitrate_kbps: metadata.current_bitrate_kbps,
        bitrate_timeline_kbps: Vec::new(),
        cover_art_path: metadata.cover_art_path.clone(),
        cover_art_stamp: metadata.cover_art_stamp,
        cover_read_at: metadata.cover_read_at,
        file_fingerprint: metadata.file_fingerprint,
    }
}

/// The bridge thread and its channels. Stop it with [`Self::shutdown`];
/// dropping the handle leaves the thread running on its own until it sees
/// the command channel close.
pub struct FrontendBridgeHandle {
    tx: Sender<BridgeCommand>,
    rx: Receiver<BridgeEvent>,
    spectral_rx: Receiver<AnalysisEvent>,
    spectral_generation: Arc<AtomicU64>,
    spectrogram_stops: Arc<SpectrogramStops>,
    import_gate: Arc<imports::ImportGate>,
    thread: BridgeThread,
}

/// The thread running the bridge loop.
pub(crate) struct BridgeThread {
    thread: JoinableThread,
    /// Set when the loop has stopped with the settings, the session, and
    /// Last.fm's queue saved.
    saved: Arc<AtomicBool>,
}

impl BridgeThread {
    /// Wait until `deadline` for the bridge loop to stop. Returns false if
    /// a save failed, or if the loop is still running at the deadline; it is
    /// left running then.
    pub(crate) fn join_by(self, deadline: Instant) -> bool {
        self.thread.join_by(deadline) && self.saved.load(Ordering::Acquire)
    }
}

/// The parts of a [`FrontendBridgeHandle`], for a frontend that drives them
/// itself.
pub(crate) struct BridgeParts {
    pub(crate) commands: Sender<BridgeCommand>,
    pub(crate) events: Receiver<BridgeEvent>,
    pub(crate) spectra: Receiver<AnalysisEvent>,
    pub(crate) spectral_generation: Arc<AtomicU64>,
    pub(crate) spectrogram_stops: Arc<SpectrogramStops>,
    pub(crate) thread: BridgeThread,
}

/// Run on each path before the metadata worker reads it.
#[cfg(test)]
type MetadataReadHook = Box<dyn Fn(&Path) + Send>;

struct BridgeRuntimeOptions {
    #[cfg(test)]
    metadata_read_hook: Option<MetadataReadHook>,
    persisted_state_enabled: bool,
    /// A Last.fm service to use instead of starting one.
    #[cfg(test)]
    lastfm: Option<(LastFmHandle, Receiver<LastFmEvent>)>,
    /// The settings, read before the bridge starts its workers.
    settings: Option<BridgeSettings>,
    load_failures: persist::LoadFailures,
    /// A library database of the test's own, instead of the process's.
    #[cfg(test)]
    library_db: Option<PathBuf>,
    /// Whether the library watches its roots as the settings say. Tests
    /// share the process's library database, so they watch only when they
    /// ask to.
    #[cfg(test)]
    library_watching: bool,
}

// Only the test build's fields all start at their type's default.
#[cfg_attr(
    test,
    expect(
        clippy::derivable_impls,
        reason = "the non-test build persists its state by default"
    )
)]
impl Default for BridgeRuntimeOptions {
    fn default() -> Self {
        Self {
            #[cfg(test)]
            metadata_read_hook: None,
            persisted_state_enabled: cfg!(not(test)),
            settings: None,
            load_failures: persist::LoadFailures::default(),
            #[cfg(test)]
            lastfm: None,
            #[cfg(test)]
            library_db: None,
            #[cfg(test)]
            library_watching: false,
        }
    }
}

/// The metadata service, which runs the test's read hook, if it has one,
/// before each read.
#[cfg(test)]
fn spawn_metadata_service(
    options: &mut BridgeRuntimeOptions,
) -> (MetadataService, Receiver<MetadataEvent>) {
    match options.metadata_read_hook.take() {
        Some(hook) => MetadataService::with_read_hook(hook),
        None => MetadataService::new(),
    }
}

#[cfg(not(test))]
fn spawn_metadata_service(
    _: &mut BridgeRuntimeOptions,
) -> (MetadataService, Receiver<MetadataEvent>) {
    MetadataService::new()
}

/// The library service, on the test's own database if it has one.
#[cfg(test)]
fn spawn_library_service(
    options: &mut BridgeRuntimeOptions,
) -> (LibraryService, Receiver<LibraryEvent>) {
    match options.library_db.take() {
        Some(path) => LibraryService::at_database(path),
        None => LibraryService::new(),
    }
}

#[cfg(not(test))]
fn spawn_library_service(_: &mut BridgeRuntimeOptions) -> (LibraryService, Receiver<LibraryEvent>) {
    LibraryService::new()
}

impl FrontendBridgeHandle {
    /// Start the bridge thread.
    ///
    /// # Errors
    ///
    /// Returns a message if the thread cannot be started.
    pub fn spawn() -> Result<Self, String> {
        Self::spawn_with_options(BridgeRuntimeOptions::default())
    }

    fn spawn_with_options(options: BridgeRuntimeOptions) -> Result<Self, String> {
        let (cmd_tx, cmd_rx) = unbounded::<BridgeCommand>();
        let (event_tx, event_rx) = event_channel();
        let (spectral_tx, spectral_rx) = bounded::<AnalysisEvent>(4);
        let spectral_generation = Arc::new(AtomicU64::new(0));
        let spectrogram_stops = Arc::new(SpectrogramStops::default());
        let spectral_route = SpectrogramOutputRoute {
            sender: spectral_tx,
            generation: Arc::clone(&spectral_generation),
            stops: Arc::clone(&spectrogram_stops),
        };

        // Cover art goes to the cache directory of the user this bridge
        // starts for, like its settings, session, and library. The threads
        // started here and by the bridge thread keep to it.
        let _covers = crate::metadata::EmbeddedCoverCache::rebind_shared();
        let imports = imports::ImportWorker::new();
        let import_gate = imports.gate();
        let saved = Arc::new(AtomicBool::new(false));
        let saved_by_loop = Arc::clone(&saved);
        // The bridge saves in the config directory of the test that starts it.
        #[cfg(test)]
        let config_dir = crate::paths::config_dir_override();
        let thread = spawn_joinable("ferrous-bridge", move || {
            #[cfg(test)]
            crate::paths::set_config_dir_override(config_dir);
            let all_saved = run_bridge_loop(&cmd_rx, &event_tx, options, spectral_route, imports);
            saved_by_loop.store(all_saved, Ordering::Release);
        })
        .map_err(|error| format!("failed to start the bridge thread: {error}"))?;
        let thread = BridgeThread { thread, saved };
        Ok(Self {
            tx: cmd_tx,
            rx: event_rx,
            spectral_rx,
            spectral_generation,
            spectrogram_stops,
            import_gate,
            thread,
        })
    }

    /// Stop the bridge and wait, up to [`BRIDGE_SHUTDOWN_TIMEOUT`], for it
    /// to save the settings, the session, and Last.fm's queue, and to stop
    /// playback. Returns false if it is still running then, if one of them
    /// was not saved, if an export timed out, or if playback left a file open.
    #[must_use]
    pub fn shutdown(self) -> bool {
        let _ = self.tx.send(BridgeCommand::Shutdown);
        self.thread
            .join_by(Instant::now() + BRIDGE_SHUTDOWN_TIMEOUT)
    }

    pub fn command(&self, cmd: BridgeCommand) {
        let _ = self.tx.send(cmd);
    }

    #[must_use]
    pub fn recv_timeout(&self, timeout: Duration) -> Option<BridgeEvent> {
        select! {
            recv(self.rx) -> event => event.ok(),
            recv(self.spectral_rx) -> event => event.ok().and_then(Self::spectral_event),
            default(timeout) => None,
        }
    }

    #[must_use]
    pub fn try_recv(&self) -> Option<BridgeEvent> {
        self.rx.try_recv().ok().or_else(|| {
            self.spectral_rx
                .try_recv()
                .ok()
                .and_then(Self::spectral_event)
        })
    }

    fn spectral_event(event: AnalysisEvent) -> Option<BridgeEvent> {
        match event {
            AnalysisEvent::PrecomputedSpectrogramChunk(chunk) => {
                Some(BridgeEvent::PrecomputedSpectrogramChunk(chunk))
            }
            AnalysisEvent::Snapshot(_)
            | AnalysisEvent::WorkerFailed(_)
            | AnalysisEvent::FileEndsEarly { .. } => None,
        }
    }

    /// The gate that file renames go through to reach this bridge in order.
    pub(crate) fn import_gate(&self) -> Arc<imports::ImportGate> {
        Arc::clone(&self.import_gate)
    }

    pub(crate) fn into_parts(self) -> BridgeParts {
        BridgeParts {
            commands: self.tx,
            events: self.rx,
            spectra: self.spectral_rx,
            spectral_generation: self.spectral_generation,
            spectrogram_stops: self.spectrogram_stops,
            thread: self.thread,
        }
    }
}

/// How long shutdown waits for the Last.fm service to save its queue.
const LASTFM_SHUTDOWN_TIMEOUT: Duration = Duration::from_secs(2);
/// How long a save before quitting waits for Last.fm to save its
/// scrobbles. Last.fm may be waiting for the network, which the save does
/// not wait for; the UI gives up on the whole save after 5 s.
const QUIT_SAVE_LASTFM_TIMEOUT: Duration = Duration::from_secs(2);

/// How long shutdown waits for the playback engine to stop and tell which
/// files it could not release. Stopping takes milliseconds, as the engine
/// does not wait for reads that do not return.
const PLAYBACK_SHUTDOWN_TIMEOUT: Duration = Duration::from_millis(500);

/// An export runs alongside the other shutdown work, including Last.fm.
/// A slow destination gets time to flush without extending the bridge bound.
const PLAYLIST_EXPORT_SHUTDOWN_TIMEOUT: Duration = Duration::from_secs(2);

/// How long stopping the bridge waits for its thread to end.
///
/// Its shutdown waits up to [`LASTFM_SHUTDOWN_TIMEOUT`] for Last.fm, which
/// may be in the middle of a request, then up to
/// [`ANALYSIS_SHUTDOWN_TIMEOUT`] for the analysis threads, and up to
/// [`LIBRARY_SHUTDOWN_TIMEOUT`] for the library worker to stop a scan and
/// close its database. The second left covers the settings and session
/// saves, a few small files, and stopping playback, which waits up to
/// [`PLAYBACK_SHUTDOWN_TIMEOUT`]. The playlist export deadline starts before
/// these saves and must fit within the Last.fm allowance plus that second.
/// A normal shutdown takes milliseconds. The bound only keeps a stuck one
/// from holding the app open.
pub(crate) const BRIDGE_SHUTDOWN_TIMEOUT: Duration = LASTFM_SHUTDOWN_TIMEOUT
    .saturating_add(ANALYSIS_SHUTDOWN_TIMEOUT)
    .saturating_add(LIBRARY_SHUTDOWN_TIMEOUT)
    .saturating_add(Duration::from_secs(1));

struct BridgeLoopRuntime {
    imports: imports::ImportWorker,
    playlist_export: Option<JoinableThread>,
    tree_worker: tree_worker::TreeWorker,
    alias_worker: library_alias::LibraryAliasWorker,
    queue_validator: queue_validation::QueueValidationWorker,
    edit_refreshes: edit_refresh::EditRefreshWorker,
    /// The [`crate::library::next_file_sequence`] number of the last rename
    /// applied.
    applied_rename_sequence: u64,
    analysis: AnalysisEngine,
    analysis_rx: Receiver<AnalysisEvent>,
    playback: PlaybackEngine,
    playback_rx: Receiver<PlaybackEvent>,
    metadata: MetadataService,
    metadata_rx: Receiver<MetadataEvent>,
    library: LibraryService,
    library_rx: Receiver<LibraryEvent>,
    search_query_tx: Sender<SearchWorkerQuery>,
    search_results_rx: Receiver<BridgeSearchResultsFrame>,
    queue_search_tx: Sender<queue_search::QueueSearchJob>,
    queue_search_results_rx: Receiver<QueueSearchFrame>,
    queue_search: queue_search::QueueSearchRequests,
    apply_album_art_tx: Sender<ApplyAlbumArtRequest>,
    apply_album_art_rx: Receiver<ApplyAlbumArtEvent>,
    lastfm: LastFmHandle,
    lastfm_rx: Receiver<LastFmEvent>,
    state: BridgeState,
    lastfm_tracker: LastFmPlaybackTracker,
    flags: BridgeLoopFlags,
    last_settings_save: Instant,
    last_session_save: Instant,
    last_saved_session: Option<SessionSnapshot>,
    /// When the session, with the position of the current track, was last
    /// handed over to be saved.
    last_position_save: Instant,
    /// Saves the settings and the session off the bridge thread.
    persist: persist::PersistWorker,
    save_errors: SaveErrors,
    load_failures: persist::LoadFailures,
    quit_save: QuitSave,
    playing_poll_interval: Duration,
    last_playing_poll: Instant,
    diagnostics: BridgeLoopDiagnostics,
    analysis_snapshot_interval: Duration,
    playing_snapshot_interval: Duration,
    paused_snapshot_interval: Duration,
    last_snapshot_emit: Instant,
    snapshot_plan: BridgeSnapshotPlan,
    tree_emit_interval: Duration,
    tree_emit_min_track_delta: usize,
    last_tree_emit_at: Option<Instant>,
    /// Rows that changed since the tree was last requested; while a scan
    /// runs, the tree is rebuilt only for enough of them.
    rows_changed_since_tree: usize,
    /// Whether the library changed since the tree was last requested.
    tree_stale: bool,
    /// The search revision of the library the search worker last got.
    search_revision_sent: u64,
    deferred_tree_rebuild_at: Option<Instant>,
    persisted_state_enabled: bool,
    /// How often each worker was restarted after it stopped.
    worker_restarts: HashMap<Worker, u32>,
    /// The workers whose last result said that they stop, and why: the end
    /// of their results that follows is no crash to report.
    stops_explained: HashSet<Worker>,
    /// How often the loop woke because a worker had stopped.
    #[cfg(test)]
    stopped_worker_wakes: usize,
    /// The newest persistence request answered.
    #[cfg(test)]
    persist_answered: u64,
}

struct BridgeLoopFlags {
    running: bool,
    settings_dirty: bool,
    settings_save_timing: SettingsSaveTiming,
    session_dirty: bool,
    pending_snapshot: SnapshotUrgency,
}

struct BridgeLoopDiagnostics {
    profile_enabled: bool,
    profile_last: Instant,
    prof_snapshots_sent: usize,
    prof_snapshots_dropped: usize,
}

struct BridgeSnapshotPlan {
    include_tree_in_next_snapshot: bool,
}

/// When dirty settings are saved.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub(super) enum SettingsSaveTiming {
    /// With the periodic save.
    #[default]
    Periodic,
    /// Without waiting for the periodic save.
    Now,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Default)]
enum SnapshotUrgency {
    #[default]
    None,
    Heartbeat,
    Analysis,
    Immediate,
}

impl SnapshotUrgency {
    fn is_pending(self) -> bool {
        !matches!(self, Self::None)
    }
}

enum BridgeLoopWake {
    Import(imports::ImportMessage),
    Tree(tree_worker::TreeResult),
    LibraryAlias(library_alias::AliasResult),
    QueueValidated(queue_validation::ValidationResult),
    EditsRefreshed(edit_refresh::RefreshResult),
    Command(BridgeCommand),
    Playback(PlaybackEvent),
    Analysis(AnalysisEvent),
    Metadata(MetadataEvent),
    Library(LibraryEvent),
    SearchResults(BridgeSearchResultsFrame),
    QueueSearchResults(QueueSearchFrame),
    ApplyAlbumArt(ApplyAlbumArtEvent),
    LastFm(LastFmEvent),
    Persisted(persist::PersistOutcome),
    /// A worker's channel to the loop closed: the worker thread has ended.
    WorkerStopped(Worker),
    Tick,
    Shutdown,
}

/// A thread that sends the bridge loop its results.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum Worker {
    Imports,
    LibraryTree,
    LibraryAlias,
    QueueValidation,
    EditRefresh,
    Playback,
    Analysis,
    Metadata,
    Library,
    Search,
    ApplyAlbumArt,
    LastFm,
    Persist,
}

impl Worker {
    /// What the user loses while the worker is stopped.
    fn feature(self) -> &'static str {
        match self {
            Self::Imports => "Adding files to the queue",
            Self::LibraryTree => "The library view",
            Self::LibraryAlias => "Finding tracks in the library by another path",
            Self::QueueValidation => "Checking the queue's files",
            Self::EditRefresh => "Showing saved tag edits",
            Self::Playback => "Playback",
            Self::Analysis => "The waveform and spectrogram",
            Self::Metadata => "Track details",
            Self::Library => "The library",
            Self::Search => "Search",
            Self::ApplyAlbumArt => "Applying album art",
            Self::LastFm => "Last.fm scrobbling",
            Self::Persist => "Saving the settings and the queue",
        }
    }

    /// The category of the errors that say the worker stopped.
    fn category(self) -> ErrorCategory {
        match self {
            Self::Imports | Self::QueueValidation | Self::Playback => ErrorCategory::Playback,
            Self::LibraryTree
            | Self::LibraryAlias
            | Self::Metadata
            | Self::Library
            | Self::Search
            | Self::ApplyAlbumArt => ErrorCategory::Library,
            Self::EditRefresh => ErrorCategory::Tags,
            Self::Analysis => ErrorCategory::Analysis,
            Self::LastFm => ErrorCategory::LastFm,
            Self::Persist => ErrorCategory::Settings,
        }
    }

    /// Whether a new thread can take over: it must hold no state that
    /// outlives a request, and the loop must own all of its channels.
    fn restartable(self) -> bool {
        matches!(
            self,
            Self::LibraryTree
                | Self::LibraryAlias
                | Self::QueueValidation
                | Self::EditRefresh
                | Self::Search
                | Self::ApplyAlbumArt
                | Self::Persist
        )
    }
}

/// How often a worker that keeps stopping is restarted before the loop
/// stops listening to it.
const MAX_WORKER_RESTARTS: u32 = 3;

/// The farthest the library view's top edge is saved from the top of the
/// row at it, in pixels. The rows' height follows the font size, so this
/// only rules out nonsense; the UI bounds it the same way.
pub(super) const MAX_LIBRARY_VIEW_ANCHOR_OFFSET: f32 = 4096.0;

fn env_duration_ms(var: &str, default: u64, min: u64, max: u64) -> Duration {
    Duration::from_millis(
        std::env::var(var)
            .ok()
            .and_then(|raw| raw.parse::<u64>().ok())
            .map_or(default, |v| v.clamp(min, max)),
    )
}

impl BridgeLoopRuntime {
    #[cfg(test)]
    fn new(options: BridgeRuntimeOptions, spectral_tx: Option<SpectrogramOutputRoute>) -> Self {
        Self::with_imports(options, spectral_tx, imports::ImportWorker::new())
    }

    fn with_imports(
        mut options: BridgeRuntimeOptions,
        spectral_tx: Option<SpectrogramOutputRoute>,
        imports: imports::ImportWorker,
    ) -> Self {
        let (analysis, analysis_rx) = AnalysisEngine::new_with_spectrogram_output(spectral_tx);
        let (playback, playback_rx) = PlaybackEngine::new(analysis.sender());
        let (metadata, metadata_rx) = spawn_metadata_service(&mut options);
        let (library, library_rx) = spawn_library_service(&mut options);
        let search = spawn_search_worker();
        let (apply_album_art_tx, apply_album_art_event_rx) = spawn_apply_album_art_worker();

        let (state, lastfm, lastfm_rx) =
            prepare_initial_bridge_state(&mut options, &analysis, &playback);
        #[cfg(test)]
        let watching = state.settings.library_watch_enabled && options.library_watching;
        #[cfg(not(test))]
        let watching = state.settings.library_watch_enabled;
        library.set_include_videos(state.settings.include_videos);
        library.set_watching(watching);

        let playing_poll_interval = env_duration_ms("FERROUS_PLAYBACK_POLL_MS", 40, 8, 500);
        let playing_snapshot_interval =
            env_duration_ms("FERROUS_BRIDGE_PLAYING_HEARTBEAT_MS", 40, 16, 1000);
        let analysis_snapshot_interval =
            env_duration_ms("FERROUS_BRIDGE_ANALYSIS_SNAPSHOT_MS", 16, 8, 1000);
        let paused_snapshot_interval =
            env_duration_ms("FERROUS_BRIDGE_PAUSED_HEARTBEAT_MS", 333, 125, 1000);
        Self {
            playlist_export: None,
            imports,
            tree_worker: tree_worker::TreeWorker::new(),
            alias_worker: library_alias::LibraryAliasWorker::new(),
            queue_validator: queue_validation::QueueValidationWorker::new(),
            edit_refreshes: edit_refresh::EditRefreshWorker::new(),
            applied_rename_sequence: 0,
            analysis,
            analysis_rx,
            playback,
            playback_rx,
            metadata,
            metadata_rx,
            library,
            library_rx,
            search_query_tx: search.query_tx,
            search_results_rx: search.results_rx,
            queue_search_tx: search.queue_tx,
            queue_search_results_rx: search.queue_results_rx,
            queue_search: queue_search::QueueSearchRequests::default(),
            apply_album_art_tx,
            apply_album_art_rx: apply_album_art_event_rx,
            lastfm,
            lastfm_rx,
            state,
            lastfm_tracker: LastFmPlaybackTracker::default(),
            flags: BridgeLoopFlags {
                running: true,
                settings_dirty: false,
                settings_save_timing: SettingsSaveTiming::Periodic,
                session_dirty: false,
                pending_snapshot: SnapshotUrgency::None,
            },
            last_settings_save: Instant::now(),
            last_session_save: Instant::now(),
            last_saved_session: None,
            last_position_save: Instant::now(),
            persist: persist::PersistWorker::new(options.load_failures.clone()),
            load_failures: options.load_failures,
            save_errors: SaveErrors::default(),
            quit_save: QuitSave::default(),
            playing_poll_interval,
            last_playing_poll: Instant::now()
                .checked_sub(playing_poll_interval)
                .unwrap_or_else(Instant::now),
            diagnostics: BridgeLoopDiagnostics {
                profile_enabled: cfg!(feature = "profiling-logs")
                    && std::env::var_os("FERROUS_PROFILE").is_some(),
                profile_last: Instant::now(),
                prof_snapshots_sent: 0,
                prof_snapshots_dropped: 0,
            },
            analysis_snapshot_interval,
            playing_snapshot_interval,
            paused_snapshot_interval,
            last_snapshot_emit: Instant::now(),
            snapshot_plan: BridgeSnapshotPlan {
                include_tree_in_next_snapshot: true,
            },
            tree_emit_interval: scan_tree_emit_interval(),
            tree_emit_min_track_delta: scan_tree_emit_min_track_delta(),
            last_tree_emit_at: None,
            rows_changed_since_tree: 0,
            tree_stale: false,
            search_revision_sent: 0,
            deferred_tree_rebuild_at: None,
            persisted_state_enabled: options.persisted_state_enabled,
            worker_restarts: HashMap::new(),
            stops_explained: HashSet::new(),
            #[cfg(test)]
            stopped_worker_wakes: 0,
            #[cfg(test)]
            persist_answered: 0,
        }
    }

    /// Run until shutdown. Returns whether the settings, the session, and
    /// Last.fm's queue were saved, any export finished and playback released its files.
    fn run(&mut self, cmd_rx: &Receiver<BridgeCommand>, event_tx: &Sender<BridgeEvent>) -> bool {
        log_info(ErrorCategory::System, &event_log::backend_started_line());
        self.emit_initial_snapshot(event_tx);
        while self.flags.running {
            let wake = self.wait_for_wake(cmd_rx);
            self.handle_wake(wake, event_tx);
            self.expire_quit_save(Instant::now(), event_tx);
            self.maybe_log_profile();
            self.maybe_persist();
        }
        let saved = self.shutdown(event_tx);
        log_info(
            ErrorCategory::System,
            if saved {
                "Backend stopped cleanly: the settings, the queue and the scrobbles are saved."
            } else {
                "Backend stopped, but not everything was saved; the errors logged with this line say what."
            },
        );
        saved
    }

    fn emit_initial_snapshot(&mut self, event_tx: &Sender<BridgeEvent>) {
        for (failure, reported) in [
            (&self.load_failures.settings, &mut self.save_errors.settings),
            (&self.load_failures.session, &mut self.save_errors.session),
        ] {
            if let Some(failure) = failure {
                report_save(Err(failure.clone()), reported, event_tx);
            }
        }
        if !self.emit_snapshot(event_tx) {
            self.flags.pending_snapshot = SnapshotUrgency::Immediate;
        }
    }

    fn wait_for_wake(&mut self, cmd_rx: &Receiver<BridgeCommand>) -> BridgeLoopWake {
        let wake_delay = self.next_wake_delay();
        select! {
            recv(&self.imports.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Imports), BridgeLoopWake::Import),
            recv(&self.tree_worker.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::LibraryTree), BridgeLoopWake::Tree),
            recv(&self.alias_worker.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::LibraryAlias), BridgeLoopWake::LibraryAlias),
            recv(&self.queue_validator.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::QueueValidation), BridgeLoopWake::QueueValidated),
            recv(&self.edit_refreshes.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::EditRefresh), BridgeLoopWake::EditsRefreshed),
            recv(cmd_rx) -> msg => {
                match msg {
                    Ok(cmd) => BridgeLoopWake::Command(cmd),
                    Err(_) => BridgeLoopWake::Shutdown,
                }
            }
            recv(&self.playback_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Playback), BridgeLoopWake::Playback),
            recv(&self.analysis_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Analysis), BridgeLoopWake::Analysis),
            recv(&self.metadata_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Metadata), BridgeLoopWake::Metadata),
            recv(&self.library_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Library), BridgeLoopWake::Library),
            recv(&self.search_results_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Search), BridgeLoopWake::SearchResults),
            recv(&self.queue_search_results_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Search), BridgeLoopWake::QueueSearchResults),
            recv(&self.apply_album_art_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::ApplyAlbumArt), BridgeLoopWake::ApplyAlbumArt),
            recv(&self.lastfm_rx) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::LastFm), BridgeLoopWake::LastFm),
            recv(&self.persist.results) -> msg => msg.map_or(BridgeLoopWake::WorkerStopped(Worker::Persist), BridgeLoopWake::Persisted),
            recv(after(wake_delay)) -> _ => BridgeLoopWake::Tick,
        }
    }

    /// Playback is polled for its position only while it plays. Paused or
    /// stopped, the engine reports each change itself, so the bridge sleeps
    /// until an event or a command wakes it.
    fn next_playback_poll_delay(&self) -> Option<Duration> {
        (self.state.playback.state == PlaybackState::Playing || self.state.playback.scrub_id != 0)
            .then(|| {
                self.playing_poll_interval
                    .saturating_sub(self.last_playing_poll.elapsed())
            })
    }

    fn next_snapshot_emit_delay(&self) -> Option<Duration> {
        match self.flags.pending_snapshot {
            SnapshotUrgency::None => None,
            SnapshotUrgency::Immediate => Some(Duration::from_millis(8)),
            SnapshotUrgency::Analysis => Some(
                self.analysis_snapshot_interval
                    .saturating_sub(self.last_snapshot_emit.elapsed()),
            ),
            SnapshotUrgency::Heartbeat => self
                .snapshot_heartbeat_interval()
                .map(|interval| interval.saturating_sub(self.last_snapshot_emit.elapsed())),
        }
    }

    fn snapshot_heartbeat_interval(&self) -> Option<Duration> {
        if self.state.playback.scrub_id != 0 {
            return Some(Duration::from_millis(16));
        }
        match self.state.playback.state {
            PlaybackState::Playing => Some(self.playing_snapshot_interval),
            PlaybackState::Paused if self.state.playback.current.is_some() => {
                Some(self.paused_snapshot_interval)
            }
            _ => None,
        }
    }

    fn next_wake_delay(&self) -> Duration {
        let mut delay = Duration::from_secs(24 * 60 * 60);
        for candidate in [
            self.next_playback_poll_delay(),
            self.next_snapshot_emit_delay(),
            self.next_pending_search_retry_delay(),
            self.next_deferred_tree_rebuild_delay(),
            self.next_settings_save_delay(),
            self.next_session_save_delay(),
            self.quit_save
                .deadline
                .map(|deadline| deadline.saturating_duration_since(Instant::now())),
        ]
        .into_iter()
        .flatten()
        {
            delay = delay.min(candidate);
        }
        delay
    }

    fn next_pending_search_retry_delay(&self) -> Option<Duration> {
        self.state
            .pending_search_results
            .as_ref()
            .map(|_| Duration::from_millis(8))
    }

    fn next_deferred_tree_rebuild_delay(&self) -> Option<Duration> {
        self.deferred_tree_rebuild_at
            .map(|deadline| deadline.saturating_duration_since(Instant::now()))
    }

    fn next_settings_save_delay(&self) -> Option<Duration> {
        self.flags.settings_dirty.then(|| {
            if self.flags.settings_save_timing == SettingsSaveTiming::Now {
                Duration::ZERO
            } else {
                Duration::from_secs(2).saturating_sub(self.last_settings_save.elapsed())
            }
        })
    }

    fn next_session_save_delay(&self) -> Option<Duration> {
        self.flags
            .session_dirty
            .then(|| Duration::from_secs(2).saturating_sub(self.last_session_save.elapsed()))
    }

    fn handle_wake(&mut self, wake: BridgeLoopWake, event_tx: &Sender<BridgeEvent>) {
        let mut urgency = match wake {
            BridgeLoopWake::Import(imports::ImportMessage::Finished(result)) => {
                self.apply_import_result(result, event_tx)
            }
            BridgeLoopWake::Import(imports::ImportMessage::Renamed {
                number,
                renames,
                details,
                sequence,
            }) => self.apply_renamed_paths(number, renames, details, sequence, event_tx),
            BridgeLoopWake::Tree(result) => self.apply_tree_result(result),
            BridgeLoopWake::LibraryAlias(result) => self.apply_library_alias(result),
            BridgeLoopWake::QueueValidated(result) => {
                let (changed, problem) = self.queue_validator.apply(result, &mut self.state);
                // The queue shows what it could read, or the file names,
                // and the files still play; playing one that fails is
                // reported then. So this is only logged.
                if let Some(problem) = problem {
                    log_warning(ErrorCategory::Playback, &problem);
                }
                if changed {
                    self.state.refresh_queue_rows();
                    self.flags.session_dirty = true;
                    SnapshotUrgency::Immediate
                } else {
                    SnapshotUrgency::None
                }
            }
            BridgeLoopWake::EditsRefreshed(result) => self.apply_edit_refresh(result, event_tx),
            BridgeLoopWake::Command(cmd) => self.handle_command(cmd, event_tx),
            BridgeLoopWake::Playback(event) => self.handle_playback_event(event, event_tx),
            BridgeLoopWake::Analysis(event) => self.handle_analysis_event(event, event_tx),
            BridgeLoopWake::Metadata(event) => self.handle_metadata_event(event),
            BridgeLoopWake::Library(event) => self.handle_library_events(Some(event)),
            BridgeLoopWake::SearchResults(frame) => self.handle_search_results(frame),
            BridgeLoopWake::QueueSearchResults(frame) => {
                // The rows name the revision they were found in; the UI
                // takes them only for that revision.
                let _ = try_send_event(event_tx, BridgeEvent::QueueSearchResults(frame));
                SnapshotUrgency::None
            }
            BridgeLoopWake::ApplyAlbumArt(event) => {
                self.handle_apply_album_art_event(event, event_tx)
            }
            BridgeLoopWake::LastFm(event) => self.handle_lastfm_event(event, event_tx),
            BridgeLoopWake::Persisted(outcome) => {
                self.apply_persist_outcome(outcome, event_tx);
                SnapshotUrgency::None
            }
            BridgeLoopWake::WorkerStopped(worker) => {
                self.handle_stopped_worker(worker, event_tx);
                SnapshotUrgency::None
            }
            BridgeLoopWake::Tick => SnapshotUrgency::None,
            BridgeLoopWake::Shutdown => {
                self.flags.running = false;
                SnapshotUrgency::None
            }
        };
        urgency = urgency.max(self.drain_pending_updates(event_tx));
        self.read_patched_library_rows();
        self.send_library_to_search();
        if commands::finish_pending_reveal(&mut self.state, event_tx) {
            // The rows it opened, which a tree asked for before would
            // close again.
            self.request_tree();
            self.flags.session_dirty = true;
            urgency = SnapshotUrgency::Immediate;
        }
        self.request_library_aliases();
        self.note_snapshot_urgency(urgency);
        self.maybe_emit_pending_snapshot(event_tx);
    }

    /// Have the library worker read again the rows the bridge changed
    /// itself. Its changes reach the bridge as events, after any it sent
    /// before, so the bridge's copy ends with what the database has even if
    /// it applied a change, such as a rename's, after a newer one.
    fn read_patched_library_rows(&mut self) {
        if self.state.library_rows_to_read.is_empty() {
            return;
        }
        let mut paths = std::mem::take(&mut self.state.library_rows_to_read);
        paths.sort_unstable();
        paths.dedup();
        self.library.command(LibraryCommand::ReadRows(paths));
    }

    fn apply_import_result(
        &mut self,
        result: imports::ImportResult,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        let changes = self.imports.complete(result);
        self.apply_queue_changes(changes, event_tx)
    }

    /// Apply the files renamed on disk by rename `number`. Imports that have
    /// no result yet read the files after the renames, so they are left
    /// alone; see [`imports::ImportGate`].
    fn apply_renamed_paths(
        &mut self,
        number: u64,
        renames: Arc<PathRenames>,
        mut details: imports::RenamedDetails,
        sequence: u64,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        self.imports.remap_pending_paths(number, &renames);
        // Refreshes and library events that read the files after the rename
        // keep their rows.
        self.edit_refreshes
            .renamed(&renames, sequence, &mut details);
        self.applied_rename_sequence = self.applied_rename_sequence.max(sequence);
        self.forget_applied_rows_once_renames_arrived();
        let current = self.state.playback.current.clone();
        if commands::refresh_renamed_paths(
            &mut self.state,
            renames,
            details,
            &self.playback,
            &self.analysis,
            &self.metadata,
            event_tx,
        ) {
            self.flags.session_dirty = true;
            self.state.refresh_queue_rows();
        }
        // Renaming the playing file continues its play. The tracker follows
        // the current path here, before the next tick could take the new
        // path for a new play.
        if self.lastfm_tracker.active_path == current {
            self.lastfm_tracker
                .active_path
                .clone_from(&self.state.playback.current);
        }
        self.request_tree();
        SnapshotUrgency::Immediate
    }

    /// Ask the edit refresh worker to read the files the tag editor saved.
    fn request_edit_refresh(&mut self, paths: Vec<PathBuf>, event_tx: &Sender<BridgeEvent>) {
        if paths.is_empty() {
            return;
        }
        if self.edit_refreshes.request(paths).is_none() {
            send_error(
                event_tx,
                BridgeError::warning(
                    ErrorCategory::Tags,
                    "The library could not be updated with the saved tag edits; \
                     a rescan of the library will show them.",
                )
                .translated(ErrorText::RefreshTags),
            );
        }
    }

    fn apply_edit_refresh(
        &mut self,
        result: edit_refresh::RefreshResult,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        let mut refresh = self.edit_refreshes.accept(result);
        self.forget_applied_rows_once_renames_arrived();
        if let Some(problem) = refresh.problem {
            send_error(
                event_tx,
                BridgeError::warning(ErrorCategory::Tags, problem)
                    .translated(ErrorText::RefreshTags),
            );
        }
        events::keep_newer_indexed_covers(&self.state, &mut refresh.indexed);
        if !commands::apply_edited_details(
            &mut self.state,
            &refresh.indexed,
            &refresh.fingerprints,
            &self.metadata,
        ) {
            return SnapshotUrgency::None;
        }
        self.flags.session_dirty = true;
        self.state.refresh_queue_rows();
        self.request_tree();
        SnapshotUrgency::Immediate
    }

    /// The refresh worker keeps the rows applied for renames numbered below
    /// them whose notifications are still on their way. Once every rename
    /// sent has been applied here, none can be: a rename numbered later reads
    /// the files after those rows were read.
    fn forget_applied_rows_once_renames_arrived(&mut self) {
        if !self.renames_on_their_way() {
            self.edit_refreshes.forget_applied();
        }
    }

    fn renames_on_their_way(&self) -> bool {
        self.imports
            .renames_sent_after(self.applied_rename_sequence)
    }

    /// Submit in command order, applying any changes already ready.
    fn submit_queue_request(
        &mut self,
        request: imports::QueueRequest,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        self.imports.include_videos = self.state.settings.include_videos;
        match self.imports.submit(request) {
            Ok(changes) => self.apply_queue_changes(changes, event_tx),
            Err(error) => {
                send_error(event_tx, BridgeError::error(ErrorCategory::Playback, error));
                SnapshotUrgency::None
            }
        }
    }

    fn apply_queue_changes(
        &mut self,
        changes: Vec<imports::QueueChange>,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        let mut urgency = SnapshotUrgency::None;
        for change in changes {
            if let Some(warning) = change.warning {
                send_error(event_tx, warning);
            }
            let Some(command) = change.command else {
                continue;
            };
            if queue::handle_queue_command(command, &mut self.state, &self.playback, event_tx) {
                self.flags.session_dirty = true;
                urgency = SnapshotUrgency::Immediate;
            }
        }
        urgency
    }

    /// Replace a worker whose thread ended with a new one, or stop listening
    /// to it, and tell the user. Either way its closed channel leaves the
    /// loop's `select!`, which would otherwise find it ready at once on every
    /// pass and never block again.
    fn handle_stopped_worker(&mut self, worker: Worker, event_tx: &Sender<BridgeEvent>) {
        #[cfg(test)]
        {
            self.stopped_worker_wakes += 1;
        }
        // A worker that said why it stops, which the user has seen, is not
        // restarted to fail again, nor reported as having crashed.
        let explained = self.stops_explained.contains(&worker);
        let restarts = self.worker_restarts.entry(worker).or_insert(0);
        let restart = !explained && worker.restartable() && *restarts < MAX_WORKER_RESTARTS;
        if restart {
            *restarts += 1;
        }
        match worker {
            Worker::LibraryTree if restart => {
                self.tree_worker = tree_worker::TreeWorker::new();
                // The tree the old worker was building is lost.
                self.request_tree();
            }
            Worker::LibraryTree => self.tree_worker.results = never(),
            // The new worker is asked again for what the old one lost.
            Worker::LibraryAlias if restart => {
                self.alias_worker = library_alias::LibraryAliasWorker::new();
            }
            Worker::LibraryAlias => self.alias_worker.results = never(),
            Worker::QueueValidation if restart => {
                self.queue_validator = queue_validation::QueueValidationWorker::new();
                self.state.queue_detail_validation_requested = true;
            }
            Worker::QueueValidation => self.queue_validator.results = never(),
            Worker::EditRefresh if restart => {
                self.edit_refreshes.restart();
            }
            Worker::EditRefresh => self.edit_refreshes.results = never(),
            // A query of either search that was running is lost; the UI
            // asks again when it types or the queue changes.
            Worker::Search if restart => {
                let search = spawn_search_worker();
                self.search_query_tx = search.query_tx;
                self.search_results_rx = search.results_rx;
                self.queue_search_tx = search.queue_tx;
                self.queue_search_results_rx = search.queue_results_rx;
            }
            Worker::Search => {
                self.search_results_rx = never();
                self.queue_search_results_rx = never();
            }
            Worker::ApplyAlbumArt if restart => {
                (self.apply_album_art_tx, self.apply_album_art_rx) = spawn_apply_album_art_worker();
            }
            Worker::ApplyAlbumArt => self.apply_album_art_rx = never(),
            Worker::Imports => self.imports.results = never(),
            Worker::Playback => self.playback_rx = never(),
            Worker::Analysis => self.analysis_rx = never(),
            Worker::Metadata => self.metadata_rx = never(),
            Worker::Library => self.library_rx = never(),
            Worker::Persist => {
                if restart {
                    self.persist.restart(self.load_failures.clone());
                } else {
                    self.persist.results = never();
                }
                self.persist_stopped(event_tx);
            }
            Worker::LastFm => {
                self.lastfm_rx = never();
                self.quit_save.lastfm_stopped = true;
                if let Some(request_id) = self.quit_save_waiting_for_lastfm() {
                    self.finish_quit_save(
                        request_id,
                        Some(QuitSaveFailure::scrobbles(SaveProblem::other(
                            "Last.fm stopped unexpectedly; scrobbles it had not saved are lost",
                        ))),
                        event_tx,
                    );
                }
            }
        }
        if explained {
            return;
        }
        let message = if restart {
            format!(
                "{} stopped unexpectedly and was restarted; \
                 a request in progress may have been lost.",
                worker.feature()
            )
        } else {
            format!(
                "{} stopped unexpectedly. Restart Ferrous to use it again.",
                worker.feature()
            )
        };
        let error = BridgeError::error(worker.category(), message);
        let error = match worker {
            Worker::Playback => error.translated(ErrorText::PlaybackStopped),
            Worker::Library => error.translated(ErrorText::LibraryStopped),
            Worker::EditRefresh => {
                error.translated(ErrorText::TagRefreshStopped { restarted: restart })
            }
            _ => error,
        };
        send_error(event_tx, error);
    }

    /// Search the queue for `query`; see [`BridgeCommand::QueueSearch`].
    /// An empty query, which the palette sends as it closes, finds nothing
    /// and lets the copy of the queue go.
    fn search_queue(&mut self, seq: u32, query: &str, event_tx: &Sender<BridgeEvent>) {
        let job = self.queue_search.job(&self.state, seq, query);
        if job.query.is_empty() {
            self.queue_search.release();
            let _ = try_send_event(
                event_tx,
                BridgeEvent::QueueSearchResults(QueueSearchFrame {
                    seq,
                    revision: job.revision,
                    ..QueueSearchFrame::default()
                }),
            );
            return;
        }
        // A worker that stopped has said so, as for global search.
        let _ = self.queue_search_tx.send(job);
    }

    fn request_tree(&mut self) {
        self.tree_stale = false;
        self.rows_changed_since_tree = 0;
        self.tree_worker.request(
            Arc::clone(&self.state.library),
            self.state.library_status.scan_in_progress,
            self.state.settings.library_sort_mode,
            self.state.expanded_keys.clone(),
        );
    }

    /// Ask the alias worker for the library's paths the bridge still
    /// needs; see [`BridgeState::paths_to_find_in_library`].
    fn request_library_aliases(&mut self) {
        let paths = self.state.paths_to_find_in_library();
        if !paths.is_empty() {
            self.alias_worker.request(&self.state.library, paths);
        }
    }

    /// Keep the library's paths the alias worker found. A Show in Library
    /// that waited for them is finished after every wake.
    fn apply_library_alias(&mut self, result: library_alias::AliasResult) -> SnapshotUrgency {
        if !self.alias_worker.take_current(&result) {
            return SnapshotUrgency::None;
        }
        let before = self.state.now_playing_library_path().map(Path::to_path_buf);
        self.state.library_aliases.store(result);
        if self.state.now_playing_library_path() == before.as_deref() {
            SnapshotUrgency::None
        } else {
            SnapshotUrgency::Immediate
        }
    }

    fn apply_tree_result(&mut self, result: tree_worker::TreeResult) -> SnapshotUrgency {
        if !self.tree_worker.is_current(&result) {
            return SnapshotUrgency::None;
        }
        self.state.pre_built_tree_bytes = result.bytes;
        self.flags.session_dirty |= self.state.expanded_keys != result.expanded;
        self.state.expanded_keys = result.expanded;
        (
            self.state.library_artist_count,
            self.state.library_album_count,
        ) = result.counts;
        self.state.library_root_track_counts = result.root_track_counts;
        self.snapshot_plan.include_tree_in_next_snapshot = true;
        SnapshotUrgency::Immediate
    }

    /// Handle a [`BridgeCommand::SelectQueueAt`]. A selection of a row that
    /// is gone is dropped, and one of the selected row changes nothing, but
    /// the UI waits for the answer to either.
    fn select_queue_row(
        &mut self,
        revision: u64,
        serial: u64,
        selected: Option<usize>,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        self.state.queue_sync.answer_selection(serial);
        let command = BridgeQueueCommand::Select(selected);
        if let Ok(Some(command)) = self.state.queue_sync.resolve(revision, command) {
            if queue::handle_queue_command(command, &mut self.state, &self.playback, event_tx) {
                self.flags.session_dirty = true;
            }
        }
        SnapshotUrgency::Immediate
    }

    /// Whether `cmd` ends what the queue held, so that queue changes still
    /// being read must not land after it.
    fn discards_pending_imports(&self, cmd: &BridgeCommand) -> bool {
        match cmd {
            BridgeCommand::Shutdown | BridgeCommand::Queue(BridgeQueueCommand::Clear) => true,
            // A redone clear or replacement, as the change it makes again.
            BridgeCommand::Queue(BridgeQueueCommand::Redo(id)) => {
                self.state.queue_undo.redo_replaces_queue(*id)
            }
            _ => false,
        }
    }

    fn handle_command(
        &mut self,
        cmd: BridgeCommand,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        #[cfg(test)]
        crate::panic_guard::test_hooks::checkpoint("bridge_command");
        if !matches!(cmd, BridgeCommand::RequestSnapshot) {
            log_debug(ErrorCategory::System, || {
                event_log::debug_command_line(&cmd)
            });
        }
        let mut cmd = match cmd {
            BridgeCommand::SaveQueueAsPlaylist { revision, path } => {
                if let Some(export) = playlist_export::start(&self.state, revision, path, event_tx)
                {
                    self.playlist_export = Some(export);
                }
                return SnapshotUrgency::None;
            }
            BridgeCommand::SelectQueueAt {
                revision,
                serial,
                selected,
            } => return self.select_queue_row(revision, serial, selected, event_tx),
            BridgeCommand::QueueAt { revision, command } => {
                match self.state.queue_sync.resolve(revision, command) {
                    Ok(Some(command)) => BridgeCommand::Queue(command),
                    Ok(None) => return SnapshotUrgency::None,
                    Err(message) => {
                        send_error(
                            event_tx,
                            BridgeError::error(ErrorCategory::Playback, message),
                        );
                        return SnapshotUrgency::None;
                    }
                }
            }
            cmd => cmd,
        };
        if let Some(request) = commands::queue_request(&mut cmd, &self.state) {
            return self.submit_queue_request(request, event_tx);
        }
        let cmd = match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::RefreshEditedPaths(paths)) => {
                self.request_edit_refresh(paths, event_tx);
                return SnapshotUrgency::None;
            }
            cmd => cmd,
        };
        if self.discards_pending_imports(&cmd) {
            self.imports.discard_pending();
        }
        if let BridgeCommand::SaveState(request_id) = &cmd {
            self.save_state_for_quit(*request_id, event_tx);
            return SnapshotUrgency::None;
        }
        if let BridgeCommand::QueueSearch { seq, query } = &cmd {
            self.search_queue(*seq, query, event_tx);
            return SnapshotUrgency::None;
        }

        let session_only = matches!(
            &cmd,
            BridgeCommand::Library(BridgeLibraryCommand::SetViewState { .. })
        );
        let rebuild_tree =
            command_requires_tree_rebuild(&cmd, self.state.settings.library_sort_mode);
        let deferred_tree_rebuild = command_tree_rebuild_delay(&cmd);
        let force_snapshot = matches!(cmd, BridgeCommand::RequestSnapshot);
        let mut command_context = BridgeCommandContext {
            playback: &self.playback,
            analysis: &self.analysis,
            library: &self.library,
            lastfm: &self.lastfm,
            lastfm_tracker: &mut self.lastfm_tracker,
            search_query_tx: &self.search_query_tx,
            apply_album_art_tx: &self.apply_album_art_tx,
            event_tx,
            running: &mut self.flags.running,
            settings_dirty: &mut self.flags.settings_dirty,
            settings_save_timing: &mut self.flags.settings_save_timing,
        };
        let changed = handle_bridge_command(cmd, &mut self.state, &mut command_context);
        let mut urgency = SnapshotUrgency::None;
        if rebuild_tree {
            self.request_tree();
            urgency = SnapshotUrgency::Immediate;
        } else if changed {
            if let Some(delay) = deferred_tree_rebuild {
                self.deferred_tree_rebuild_at = Some(Instant::now() + delay);
            }
        }
        if changed {
            self.flags.session_dirty = true;
            if !session_only {
                urgency = SnapshotUrgency::Immediate;
            }
        }
        if force_snapshot && self.flags.running {
            // The UI asks for a snapshot when it starts and when it lost
            // track of the queue, so it gets the queue whole.
            self.state.queue_sync.request_full();
            if !self.emit_snapshot(event_tx) {
                urgency = urgency.max(SnapshotUrgency::Immediate);
            }
        }
        urgency
    }

    fn handle_playback_event(
        &mut self,
        event: PlaybackEvent,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        let volume = self.state.settings.volume;
        self.state.engine_queue_commands_sent = self.playback.queue_commands_sent();
        let urgency = process_playback_event(
            event,
            &self.analysis,
            &self.metadata,
            event_tx,
            &mut self.state,
        );
        self.note_volume_set_outside(volume);
        if urgency.is_pending() {
            self.flags.session_dirty = true;
        }
        urgency
    }

    /// Save the settings if playback events changed the user's volume from
    /// `before`: a volume set outside the app, which is the user's setting
    /// as much as one set in it.
    fn note_volume_set_outside(&mut self, before: f32) {
        if self.state.settings.volume.to_bits() != before.to_bits() {
            self.flags.settings_dirty = true;
        }
    }

    fn handle_analysis_event(
        &mut self,
        event: AnalysisEvent,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        match event {
            AnalysisEvent::PrecomputedSpectrogramChunk(chunk) => {
                let _ = event_tx.send(BridgeEvent::PrecomputedSpectrogramChunk(chunk));
                SnapshotUrgency::None
            }
            AnalysisEvent::Snapshot(snapshot) => {
                let urgency = process_analysis_event(snapshot, &mut self.state);
                if urgency.is_pending() {
                    self.flags.session_dirty = true;
                }
                urgency
            }
            AnalysisEvent::WorkerFailed(message) => {
                send_error(
                    event_tx,
                    BridgeError::error(ErrorCategory::Analysis, message),
                );
                SnapshotUrgency::None
            }
            AnalysisEvent::FileEndsEarly {
                path,
                frames,
                seconds,
            } => {
                send_error(event_tx, events::file_ends_early(&path, frames, seconds));
                SnapshotUrgency::None
            }
        }
    }

    fn handle_metadata_event(&mut self, event: MetadataEvent) -> SnapshotUrgency {
        let urgency = process_metadata_event(event, &mut self.state);
        if urgency.is_pending() {
            self.flags.session_dirty = true;
        }
        self.read_playing_metadata_again();
        urgency
    }

    /// Ask for the playing file's metadata again when the metadata worker
    /// dropped its read, or a scan reported the file in another state than
    /// the metadata shown was read in; see [`events::metadata_to_read_again`].
    fn read_playing_metadata_again(&mut self) {
        if let Some(path) = events::metadata_to_read_again(&mut self.state) {
            self.metadata.request_track(
                path,
                self.state.playback.audio_track,
                self.state.playback.track_token,
            );
        }
    }

    /// Apply `first` and the library events after it as one change.
    fn handle_library_events(&mut self, first: Option<LibraryEvent>) -> SnapshotUrgency {
        let events: Vec<LibraryEvent> = first
            .into_iter()
            .chain(self.library_rx.try_iter())
            .collect();
        if events.iter().any(|event| event.stopped) {
            self.stops_explained.insert(Worker::Library);
        }
        // A rename on its way that read its files before these rows were
        // read must not replace them, nor older rows kept for it. Without
        // one, a rename sent later takes a higher number than theirs.
        if self.renames_on_their_way() {
            for event in &events {
                self.edit_refreshes
                    .library_changed(&event.changes, event.read_after);
            }
        } else {
            self.edit_refreshes.forget_applied();
        }
        let applied = apply_library_events(events, &mut self.state);
        self.read_playing_metadata_again();
        self.handle_library_refresh(applied);
        applied.urgency()
    }

    fn handle_search_results(&mut self, frame: BridgeSearchResultsFrame) -> SnapshotUrgency {
        process_search_results(frame, &mut self.state);
        SnapshotUrgency::None
    }

    fn handle_apply_album_art_event(
        &mut self,
        event: ApplyAlbumArtEvent,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        let urgency =
            process_apply_album_art_event(event, &self.metadata, event_tx, &mut self.state);
        if urgency.is_pending() {
            self.flags.session_dirty = true;
            self.deferred_tree_rebuild_at = Some(Instant::now() + Duration::from_millis(150));
        }
        urgency
    }

    fn handle_lastfm_event(
        &mut self,
        event: LastFmEvent,
        event_tx: &Sender<BridgeEvent>,
    ) -> SnapshotUrgency {
        match event {
            LastFmEvent::State(runtime) => {
                let urgency =
                    process_lastfm_state(*runtime, &mut self.state, &mut self.flags, event_tx);
                if urgency.is_pending() {
                    self.flags.session_dirty = true;
                }
                // Last.fm tells the scrobbles it saved before it sends them,
                // which can wait for the network; a save that waits for them
                // need not wait for the network too.
                if !self.lastfm_may_hold_unsaved_scrobbles() {
                    if let Some(request_id) = self.quit_save_waiting_for_lastfm() {
                        self.finish_quit_save(request_id, None, event_tx);
                    }
                }
                urgency
            }
            LastFmEvent::SavedForQuit { request_id, result } => {
                self.finish_quit_save(
                    request_id,
                    result.err().map(QuitSaveFailure::scrobbles),
                    event_tx,
                );
                SnapshotUrgency::None
            }
        }
    }

    /// Save the state for the UI to quit, and answer with what could not be
    /// saved.
    fn save_state_for_quit(&mut self, request_id: u32, event_tx: &Sender<BridgeEvent>) {
        match self.request_save_for_quit() {
            // Answered once the persistence worker has saved them.
            Ok(Some(id)) => self.quit_save.persisting.push((id, request_id)),
            Ok(None) => self.answer_save_for_quit(request_id, Ok(()), event_tx),
            Err(problem) => self.answer_save_for_quit(request_id, Err(problem), event_tx),
        }
    }

    /// Answer the save before quitting with `result`, the outcome of saving
    /// the settings and the session, once Last.fm has saved its scrobbles.
    fn answer_save_for_quit(
        &mut self,
        request_id: u32,
        result: Result<(), QuitSaveFailure>,
        event_tx: &Sender<BridgeEvent>,
    ) {
        if self.lastfm_may_hold_unsaved_scrobbles() && !self.quit_save.lastfm_stopped {
            // Quitting could lose them, so the user is told before the
            // window closes. Last.fm saves on its own thread, after the
            // scrobbles sent before, and its answer completes this one.
            self.lastfm.command(LastFmCommand::SaveForQuit(request_id));
            self.quit_save.waiting_for_lastfm = Some((request_id, result));
            self.quit_save.deadline = Some(Instant::now() + QUIT_SAVE_LASTFM_TIMEOUT);
        } else {
            let _ = try_send_event(event_tx, BridgeEvent::StateSaved { request_id, result });
        }
    }

    /// Whether Last.fm holds scrobbles only in memory, or has not yet said
    /// whether it saved the latest ones it was sent.
    fn lastfm_may_hold_unsaved_scrobbles(&self) -> bool {
        self.state.lastfm.unsaved_scrobbles || self.unconfirmed_lastfm_scrobbles() > 0
    }

    fn unconfirmed_lastfm_scrobbles(&self) -> u64 {
        self.lastfm
            .scrobbles_sent()
            .saturating_sub(self.state.lastfm.scrobbles_received)
    }

    /// Answer a save before quitting that Last.fm has kept waiting past its
    /// deadline, with the scrobbles that may be lost: Last.fm may be waiting
    /// for the network, which quitting does not wait for.
    fn expire_quit_save(&mut self, now: Instant, event_tx: &Sender<BridgeEvent>) {
        if self
            .quit_save
            .deadline
            .is_none_or(|deadline| now < deadline)
        {
            return;
        }
        let Some(request_id) = self.quit_save_waiting_for_lastfm() else {
            self.quit_save.deadline = None;
            return;
        };
        let unconfirmed = self.unconfirmed_lastfm_scrobbles();
        let unsaved = if self.state.lastfm.unsaved_scrobbles {
            self.state.lastfm.pending_scrobble_count
        } else {
            0
        };
        let at_risk = u64::try_from(unsaved)
            .unwrap_or(u64::MAX)
            .saturating_add(unconfirmed);
        if at_risk == 0 {
            // Nothing quitting would lose.
            self.finish_quit_save(request_id, None, event_tx);
            return;
        }
        // The dialog says why; the log keeps how many.
        log_warning(
            ErrorCategory::LastFm,
            &format!(
                "{at_risk} {} not saved before quitting: Last.fm is busy, possibly waiting \
                 for the network",
                if at_risk == 1 {
                    "scrobble was"
                } else {
                    "scrobbles were"
                }
            ),
        );
        let problem = QuitSaveFailure::scrobbles(SaveProblem {
            cause: SaveCause::Busy,
            folder: None,
            detail: String::new(),
        });
        self.finish_quit_save(request_id, Some(problem), event_tx);
    }

    fn quit_save_waiting_for_lastfm(&self) -> Option<u32> {
        self.quit_save
            .waiting_for_lastfm
            .as_ref()
            .map(|(request_id, _)| *request_id)
    }

    /// Answer the save before quitting with that request ID, if it waits for
    /// Last.fm, with what Last.fm could not save.
    fn finish_quit_save(
        &mut self,
        request_id: u32,
        lastfm_problem: Option<QuitSaveFailure>,
        event_tx: &Sender<BridgeEvent>,
    ) {
        if self
            .quit_save
            .waiting_for_lastfm
            .as_ref()
            .is_none_or(|(waiting, _)| *waiting != request_id)
        {
            // A save that a retry has replaced.
            return;
        }
        let Some((_, saved)) = self.quit_save.waiting_for_lastfm.take() else {
            return;
        };
        self.quit_save.deadline = None;
        let failure = QuitSaveFailure::joined(saved.err().into_iter().chain(lastfm_problem));
        let _ = try_send_event(
            event_tx,
            BridgeEvent::StateSaved {
                request_id,
                result: failure.map_or(Ok(()), Err),
            },
        );
    }

    fn poll_playback_if_due(&mut self) {
        if (self.state.playback.state == PlaybackState::Playing
            || self.state.playback.scrub_id != 0)
            && self.last_playing_poll.elapsed() >= self.playing_poll_interval
        {
            self.playback.command(PlaybackCommand::Poll);
            self.last_playing_poll = Instant::now();
        }
    }

    fn drain_pending_updates(&mut self, event_tx: &Sender<BridgeEvent>) -> SnapshotUrgency {
        self.poll_playback_if_due();
        let mut urgency = self.pump_bridge_events(event_tx);
        self.maybe_rebuild_tree_after_deferred_update();
        if !flush_pending_search_results_event(event_tx, &mut self.state.pending_search_results)
            && self.state.pending_search_results.is_some()
        {
            urgency = urgency.max(SnapshotUrgency::Immediate);
        }
        urgency
    }

    fn pump_bridge_events(&mut self, event_tx: &Sender<BridgeEvent>) -> SnapshotUrgency {
        let volume = self.state.settings.volume;
        self.state.engine_queue_commands_sent = self.playback.queue_commands_sent();
        let mut urgency = drain_playback_events(
            &self.playback_rx,
            &self.analysis,
            &self.metadata,
            event_tx,
            &mut self.state,
        );
        self.note_volume_set_outside(volume);
        let analysis_urgency = drain_analysis_events(&self.analysis_rx, event_tx, &mut self.state);
        let metadata_urgency = drain_metadata_events(&self.metadata_rx, &mut self.state);
        self.read_playing_metadata_again();
        let library_urgency = self.handle_library_events(None);
        let apply_album_art_urgency = drain_apply_album_art_events(
            &self.apply_album_art_rx,
            &self.metadata,
            event_tx,
            &mut self.state,
        );
        let mut lastfm_urgency = SnapshotUrgency::None;
        for _ in 0..8 {
            let Ok(event) = self.lastfm_rx.try_recv() else {
                break;
            };
            lastfm_urgency = lastfm_urgency.max(self.handle_lastfm_event(event, event_tx));
        }
        drain_search_results(&self.search_results_rx, &mut self.state);
        tick_lastfm_playback(&self.state, &self.lastfm, &mut self.lastfm_tracker);
        let indicator = scrobble_indicator(&self.state, &self.lastfm_tracker);
        if !indicator.same_but_listened(&self.state.scrobble_indicator) {
            lastfm_urgency = SnapshotUrgency::Immediate;
        }
        self.state.scrobble_indicator = indicator;
        if self.state.queue_detail_validation_requested {
            self.state.queue_detail_validation_requested = false;
            self.queue_validator.request(&self.state);
        }
        if apply_album_art_urgency.is_pending() {
            self.deferred_tree_rebuild_at = Some(Instant::now() + Duration::from_millis(150));
        }
        urgency = urgency
            .max(analysis_urgency)
            .max(metadata_urgency)
            .max(library_urgency)
            .max(apply_album_art_urgency)
            .max(lastfm_urgency);
        if urgency.is_pending() {
            self.flags.session_dirty = true;
        }
        urgency
    }

    /// Rebuild the tree for library changes. While a scan runs, it is
    /// rebuilt at intervals, for enough changed rows.
    fn handle_library_refresh(&mut self, applied: events::LibraryEventsApplied) {
        if applied.rows_changed > 0 {
            self.flags.session_dirty = true;
            self.deferred_tree_rebuild_at = None;
            self.state.refresh_queue_rows();
            self.tree_stale = true;
            self.rows_changed_since_tree = self
                .rows_changed_since_tree
                .saturating_add(applied.rows_changed);
        }
        let scanning = self.state.library_status.scan_in_progress;
        if self.tree_stale {
            let scan_emit_due = self
                .last_tree_emit_at
                .is_none_or(|last| last.elapsed() >= self.tree_emit_interval);
            let should_emit_tree = !scanning
                || self.last_tree_emit_at.is_none()
                || (scan_emit_due
                    && self.rows_changed_since_tree >= self.tree_emit_min_track_delta);
            if should_emit_tree {
                self.request_tree();
                self.note_snapshot_urgency(SnapshotUrgency::Immediate);
            }
        }
    }

    /// Give the search worker the library, after any change of what a
    /// search reads (a scan, a tag edit, a rename, covers), but not while a
    /// scan runs. The worker prepares its index of the library, and searches
    /// the open query, if any, again in it (#1045).
    fn send_library_to_search(&mut self) {
        let revision = self.state.library.search_revision;
        if revision == self.search_revision_sent || self.state.library_status.scan_in_progress {
            return;
        }
        self.search_revision_sent = revision;
        let _ = self
            .search_query_tx
            .send(SearchWorkerQuery::library_change(Arc::clone(
                &self.state.library,
            )));
    }

    fn maybe_rebuild_tree_after_deferred_update(&mut self) {
        let Some(deadline) = self.deferred_tree_rebuild_at else {
            return;
        };
        if Instant::now() < deadline {
            return;
        }
        self.deferred_tree_rebuild_at = None;
        self.request_tree();
        self.note_snapshot_urgency(SnapshotUrgency::Immediate);
    }

    fn note_snapshot_urgency(&mut self, urgency: SnapshotUrgency) {
        self.flags.pending_snapshot = self.flags.pending_snapshot.max(urgency);
    }

    fn maybe_emit_pending_snapshot(&mut self, event_tx: &Sender<BridgeEvent>) {
        match self.flags.pending_snapshot {
            SnapshotUrgency::None => {}
            SnapshotUrgency::Immediate => {
                let _ = self.emit_snapshot(event_tx);
            }
            SnapshotUrgency::Analysis => {
                if self.last_snapshot_emit.elapsed() >= self.analysis_snapshot_interval {
                    let _ = self.emit_snapshot(event_tx);
                }
            }
            SnapshotUrgency::Heartbeat => {
                let Some(interval) = self.snapshot_heartbeat_interval() else {
                    return;
                };
                if self.last_snapshot_emit.elapsed() >= interval {
                    let _ = self.emit_snapshot(event_tx);
                }
            }
        }
    }

    fn emit_snapshot(&mut self, event_tx: &Sender<BridgeEvent>) -> bool {
        if send_snapshot_event(
            event_tx,
            &self.state,
            self.snapshot_plan.include_tree_in_next_snapshot,
        ) {
            self.diagnostics.prof_snapshots_sent += 1;
            if self.snapshot_plan.include_tree_in_next_snapshot {
                self.last_tree_emit_at = Some(Instant::now());
            }
            self.last_snapshot_emit = Instant::now();
            self.snapshot_plan.include_tree_in_next_snapshot = false;
            self.state
                .queue_sync
                .mark_sent(self.state.selected_queue_index);
            self.flags.pending_snapshot = SnapshotUrgency::None;
            true
        } else {
            self.diagnostics.prof_snapshots_dropped += 1;
            self.flags.pending_snapshot =
                self.flags.pending_snapshot.max(SnapshotUrgency::Immediate);
            false
        }
    }

    fn maybe_log_profile(&mut self) {
        if !self.diagnostics.profile_enabled
            || self.diagnostics.profile_last.elapsed() < Duration::from_secs(1)
        {
            return;
        }
        profile_eprintln!(
            "[bridge] rss_kb={} playback_q={} analysis_q={} metadata_q={} library_q={} wave_len={} sent_snap/s={} drop_snap/s={}",
            current_rss_kb(),
            self.playback_rx.len(),
            self.analysis_rx.len(),
            self.metadata_rx.len(),
            self.library_rx.len(),
            self.state.analysis.waveform_peaks.len(),
            self.diagnostics.prof_snapshots_sent,
            self.diagnostics.prof_snapshots_dropped
        );
        self.diagnostics.prof_snapshots_sent = 0;
        self.diagnostics.prof_snapshots_dropped = 0;
        self.diagnostics.profile_last = Instant::now();
    }

    /// Hand the settings and the session to the persistence worker when
    /// they are due. Its answer comes as [`BridgeLoopWake::Persisted`].
    fn maybe_persist(&mut self) {
        let save_now =
            std::mem::take(&mut self.flags.settings_save_timing) == SettingsSaveTiming::Now;
        if !self.persisted_state_enabled {
            self.flags.settings_dirty = false;
            self.flags.session_dirty = false;
            return;
        }
        let settings = (self.flags.settings_dirty
            && (save_now || self.last_settings_save.elapsed() >= Duration::from_secs(2)))
        .then(|| {
            self.flags.settings_dirty = false;
            self.last_settings_save = Instant::now();
            self.state.settings.clone()
        });
        let mut session = None;
        if self.flags.session_dirty && self.last_session_save.elapsed() >= Duration::from_secs(2) {
            self.flags.session_dirty = false;
            self.last_session_save = Instant::now();
            let next = session_snapshot_for_state(&self.state);
            if session_save_due(
                self.last_saved_session.as_ref(),
                &next,
                self.state.playback.state == PlaybackState::Playing,
                self.last_position_save.elapsed(),
            ) {
                self.last_saved_session = Some(next.clone());
                self.last_position_save = Instant::now();
                session = Some(next);
            }
        }
        if (settings.is_some() || session.is_some())
            && self.persist.request(settings, session).is_err()
        {
            // The worker has stopped; it is restarted, or the user was told
            // that nothing is saved anymore. Either way, try again later.
            self.persist_failed();
        }
    }

    /// A save failed or never happened: keep both files due, so the
    /// periodic save tries them again.
    fn persist_failed(&mut self) {
        self.flags.settings_dirty = true;
        self.flags.session_dirty = true;
        self.last_saved_session = None;
    }

    /// Account for the saves up to `outcome.id`. A failed save is shown to
    /// the user, or, for a save before quitting, in its answer.
    fn apply_persist_outcome(
        &mut self,
        outcome: persist::PersistOutcome,
        event_tx: &Sender<BridgeEvent>,
    ) {
        // Keep the protections across writer restarts. A file we never
        // loaded can be saved only after the user moves it aside.
        if let Some(result) = &outcome.settings {
            if result.is_ok() {
                self.load_failures.settings = None;
            } else if self.load_failures.settings.is_none() {
                self.flags.settings_dirty = true;
            }
        }
        if let Some(result) = &outcome.session {
            if result.is_ok() {
                self.load_failures.session = None;
            } else if self.load_failures.session.is_none() {
                self.flags.session_dirty = true;
                self.last_saved_session = None;
            }
        }
        #[cfg(test)]
        {
            self.persist_answered = outcome.id;
        }
        let answered = self
            .quit_save
            .persisting
            .iter()
            .take_while(|(id, _)| outcome.id >= *id)
            .count();
        let quit_requests: Vec<u32> = self
            .quit_save
            .persisting
            .drain(..answered)
            .map(|(_, request_id)| request_id)
            .collect();
        if quit_requests.is_empty() {
            if let Some(result) = outcome.settings {
                report_save(result, &mut self.save_errors.settings, event_tx);
            }
            if let Some(result) = outcome.session {
                report_save(result, &mut self.save_errors.session, event_tx);
            }
            return;
        }
        let mut failures = Vec::new();
        for (result, reported, failed) in [
            (
                outcome.settings,
                &mut self.save_errors.settings,
                QuitSaveFailure::settings as fn(SaveProblem) -> QuitSaveFailure,
            ),
            (
                outcome.session,
                &mut self.save_errors.session,
                QuitSaveFailure::queue,
            ),
        ] {
            match result {
                Some(Ok(())) => *reported = None,
                Some(Err(failure)) => failures.push(failed(failure.problem)),
                None => {}
            }
        }
        let result = QuitSaveFailure::joined(failures).map_or(Ok(()), Err);
        for request_id in quit_requests {
            self.answer_save_for_quit(request_id, result.clone(), event_tx);
        }
    }

    /// The persistence worker stopped with saves it had not answered.
    fn persist_stopped(&mut self, event_tx: &Sender<BridgeEvent>) {
        self.persist_failed();
        for (_, request_id) in std::mem::take(&mut self.quit_save.persisting) {
            self.answer_save_for_quit(request_id, Err(persist_stopped_failure()), event_tx);
        }
    }

    /// Hand the settings and the session over to be saved for quitting.
    /// Returns the request to wait for, or why there is none to wait for.
    fn request_save_for_quit(&mut self) -> Result<Option<u64>, QuitSaveFailure> {
        if !self.persisted_state_enabled {
            return Ok(None);
        }
        let session = session_snapshot_for_state(&self.state);
        self.flags.settings_dirty = false;
        self.flags.session_dirty = false;
        self.last_saved_session = Some(session.clone());
        self.last_position_save = Instant::now();
        let requested = self
            .persist
            .request(Some(self.state.settings.clone()), Some(session));
        requested.map(Some).map_err(|persist::PersistStopped| {
            self.persist_failed();
            persist_stopped_failure()
        })
    }

    /// Save the settings and the session, after the saves asked for before,
    /// and wait for them. Returns whether they were saved.
    fn flush_persistence(&mut self, event_tx: &Sender<BridgeEvent>) -> bool {
        let Ok(Some(id)) = self.request_save_for_quit() else {
            return !self.persisted_state_enabled;
        };
        while let Ok(outcome) = self.persist.results.recv() {
            let done = outcome.id >= id;
            let saved = outcome.saved();
            self.apply_persist_outcome(outcome, event_tx);
            if done {
                return saved;
            }
        }
        false
    }

    /// Wait for the saves handed to the persistence worker, as the loop
    /// would, so a test can read the files.
    #[cfg(test)]
    fn settle_persistence(&mut self, event_tx: &Sender<BridgeEvent>) {
        while self.persist_answered < self.persist.last_requested() {
            let Ok(outcome) = self.persist.results.recv_timeout(Duration::from_secs(10)) else {
                panic!("the persistence worker answers");
            };
            self.apply_persist_outcome(outcome, event_tx);
        }
    }

    /// Save the state and stop the workers. Returns whether the settings,
    /// the session, and Last.fm's queue were saved, any playlist export
    /// finished and playback stopped with every file released.
    fn shutdown(&mut self, event_tx: &Sender<BridgeEvent>) -> bool {
        // Let an export finish alongside shutdown. A stalled destination
        // must not hold the window open or delay stopping playback.
        let export_deadline = Instant::now() + PLAYLIST_EXPORT_SHUTDOWN_TIMEOUT;
        // After the saves asked for before; the worker only writes files.
        let mut saved = self.flush_persistence(event_tx);
        finalize_lastfm_track(
            &self.state,
            &self.lastfm,
            &mut self.lastfm_tracker,
            Instant::now(),
        );
        // A file whose read has not returned stays open after the app quits.
        if let Some(message) = self.playback.shutdown(PLAYBACK_SHUTDOWN_TIMEOUT).problem() {
            send_error(
                event_tx,
                BridgeError::error(ErrorCategory::Playback, message)
                    .translated(ErrorText::PlaybackShutdown),
            );
            saved = false;
        }
        let lastfm_problem = match self.lastfm.shutdown(LASTFM_SHUTDOWN_TIMEOUT) {
            LastFmShutdownOutcome::Stopped => None,
            LastFmShutdownOutcome::SaveFailed(message) => Some(message),
            LastFmShutdownOutcome::Unconfirmed => Some(
                "Last.fm did not confirm shutdown; the latest scrobble may not have been saved."
                    .to_string(),
            ),
        };
        if let Some(message) = lastfm_problem {
            send_error(event_tx, BridgeError::error(ErrorCategory::LastFm, message));
            saved = false;
        }
        if self
            .playlist_export
            .take()
            .is_some_and(|export| !export.join_by(export_deadline))
        {
            send_error(
                event_tx,
                BridgeError::error(
                    ErrorCategory::System,
                    "Playlist export did not finish before shutdown.",
                ),
            );
            saved = false;
        }
        let _ = try_send_event(event_tx, BridgeEvent::Stopped);
        saved
    }
}

/// Why a save was not made: the thread that saves has stopped.
fn persist_stopped_failure() -> QuitSaveFailure {
    QuitSaveFailure::settings_and_queue(SaveProblem::other(
        "the thread that saves the settings and the queue stopped",
    ))
}

/// What a save before quitting waits for.
#[derive(Default)]
struct QuitSave {
    /// Saves whose files the persistence worker saves: the persistence
    /// request each waits for, and its request ID, oldest first.
    persisting: Vec<(u64, u32)>,
    /// A save that waits for Last.fm to save scrobbles it holds only in
    /// memory: its request ID, and how saving the settings and the session
    /// went.
    waiting_for_lastfm: Option<(u32, Result<(), QuitSaveFailure>)>,
    /// Set once the Last.fm service has stopped unexpectedly; nothing waits
    /// for it then.
    lastfm_stopped: bool,
    /// When the waiting save is answered without Last.fm.
    deadline: Option<Instant>,
}

/// The save failures last shown to the user, so a save that keeps failing
/// the same way is shown once.
#[derive(Default)]
struct SaveErrors {
    settings: Option<(PathBuf, std::io::ErrorKind)>,
    session: Option<(PathBuf, std::io::ErrorKind)>,
}

/// Show the user a failed save, unless `reported` says the same file failed
/// the same way last time. Returns whether the save succeeded.
fn report_save(
    result: Result<(), SaveFailure>,
    reported: &mut Option<(PathBuf, std::io::ErrorKind)>,
    event_tx: &Sender<BridgeEvent>,
) -> bool {
    let Err(failure) = result else {
        *reported = None;
        return true;
    };
    if reported.as_ref() != Some(&failure.identity) && send_error(event_tx, failure.bridge_error())
    {
        *reported = Some(failure.identity);
    }
    false
}

fn prepare_initial_bridge_state(
    options: &mut BridgeRuntimeOptions,
    analysis: &AnalysisEngine,
    playback: &PlaybackEngine,
) -> (BridgeState, LastFmHandle, Receiver<LastFmEvent>) {
    let mut state = BridgeState::default();
    if let Some(settings) = options.settings.take() {
        state.settings = settings;
    } else if options.persisted_state_enabled {
        options.load_failures.settings = load_settings_into(&mut state.settings).err();
    }
    state.lastfm.enabled = state.settings.integrations.lastfm_scrobbling_enabled;
    #[cfg(test)]
    let (lastfm, lastfm_rx) = options
        .lastfm
        .take()
        .unwrap_or_else(|| spawn_lastfm_service(&state.settings));
    #[cfg(not(test))]
    let (lastfm, lastfm_rx) = spawn_lastfm_service(&state.settings);
    restore_initial_bridge_state(&mut state, analysis, playback, &lastfm, options);
    (state, lastfm, lastfm_rx)
}

fn restore_initial_bridge_state(
    state: &mut BridgeState,
    analysis: &AnalysisEngine,
    playback: &PlaybackEngine,
    lastfm: &LastFmHandle,
    options: &mut BridgeRuntimeOptions,
) {
    let volume = state.settings.volume;
    state.playback.volume = volume;
    commands::command_volume(state, playback, volume);
    playback.command(PlaybackCommand::SetAudioOutput(
        state.settings.audio_output.clone(),
    ));
    playback.command(PlaybackCommand::SetReplayGain(state.settings.replay_gain));
    // Display mode first so self.display_mode is correct before
    // SetFftSize / SetSpectrogramViewMode restart the session.
    analysis.command(AnalysisCommand::SetSpectrogramDisplayMode(
        state.settings.spectrogram_display_mode,
    ));
    analysis.command(AnalysisCommand::SetSpectrogramFrequencyCap(
        state.settings.display.spectrogram_frequency_cap,
    ));
    analysis.command(AnalysisCommand::SetFftSize(state.settings.fft_size));
    analysis.command(AnalysisCommand::SetSpectrogramViewMode(
        state.settings.spectrogram_view_mode,
    ));
    lastfm.command(LastFmCommand::SetEnabled(
        state.settings.integrations.lastfm_scrobbling_enabled,
    ));
    if options.persisted_state_enabled {
        match load_session_snapshot() {
            Ok(session) => apply_session_restore(state, playback, session.as_ref()),
            Err(failure) => options.load_failures.session = Some(failure),
        }
    }
    if should_sync_queue_details_on_initial_restore(state) {
        sync_queue_details(state);
    }
}

fn should_sync_queue_details_on_initial_restore(state: &BridgeState) -> bool {
    !state.queue.is_empty() && !state.library.tracks.is_empty()
}

#[cfg_attr(
    not(feature = "profiling-logs"),
    allow(unused_variables, unused_assignments)
)]
fn run_bridge_loop(
    cmd_rx: &Receiver<BridgeCommand>,
    event_tx: &Sender<BridgeEvent>,
    mut options: BridgeRuntimeOptions,
    spectral_tx: SpectrogramOutputRoute,
    imports: imports::ImportWorker,
) -> bool {
    let ran = crate::panic_guard::catch("the bridge thread", || {
        send_window_layout(&mut options, event_tx);
        let mut runtime = BridgeLoopRuntime::with_imports(options, Some(spectral_tx), imports);
        runtime.run(cmd_rx, event_tx)
    });
    // The runtime was dropped while unwinding, which stopped its workers.
    // The relay shows the UI this reason.
    match ran {
        Ok(saved) => saved,
        Err(message) => {
            let _ = try_send_event(
                event_tx,
                BridgeEvent::Failed(engine_stopped_after(&message)),
            );
            false
        }
    }
}

/// What the UI shows for a bridge that stopped after the panic `message`
/// tells of: the status bar calls it the playback engine.
fn engine_stopped_after(message: &str) -> String {
    format!("The playback engine stopped after an {message}. Restart Ferrous to continue.")
}

/// Read the settings, before the workers start, and send the UI the window
/// layout and the queue's column widths in them, which it waits for to show
/// the window.
fn send_window_layout(options: &mut BridgeRuntimeOptions, event_tx: &Sender<BridgeEvent>) {
    let mut settings = BridgeSettings::default();
    if options.persisted_state_enabled {
        options.load_failures.settings = load_settings_into(&mut settings).err();
    }
    let _ = try_send_event(
        event_tx,
        BridgeEvent::WindowLayout {
            layout: settings.window,
            queue_columns: settings.queue_columns.widths,
            keyboard_shortcuts: settings.keyboard_shortcuts.clone(),
        },
    );
    options.settings = Some(settings);
}

/// Events waiting for the relay past which the bridge holds back the ones a
/// newer one replaces, so a relay that falls behind cannot grow memory.
const MAX_RELAY_BACKLOG: usize = 32;

/// The bridge's channel to the relay. It is unbounded, so the events the UI
/// must receive, such as errors and the answers to save requests, never
/// wait or drop; [`try_send_event`] bounds the rest.
fn event_channel() -> (Sender<BridgeEvent>, Receiver<BridgeEvent>) {
    unbounded()
}

/// Whether a newer event of the same kind replaces this one, so it can be
/// held back while the relay is behind.
fn replaced_by_newer(event: &BridgeEvent) -> bool {
    matches!(
        event,
        BridgeEvent::Snapshot(_) | BridgeEvent::SearchResults(_)
    )
}

fn relay_is_behind(event_tx: &Sender<BridgeEvent>) -> bool {
    event_tx.is_full() || event_tx.len() >= MAX_RELAY_BACKLOG
}

/// Send an event to the relay without waiting: the bridge thread drives
/// playback. An event a newer one replaces is refused while the relay is
/// behind.
/// Send `error` to Recent Issues; `BridgeClient::reportError` logs it there.
/// One that cannot be sent is logged here instead. Returns whether it was
/// sent.
pub(super) fn send_error(event_tx: &Sender<BridgeEvent>, error: BridgeError) -> bool {
    match try_send_event(event_tx, BridgeEvent::Error(error)) {
        Ok(()) => true,
        Err(unsent) => {
            if let BridgeEvent::Error(error) = unsent.into_inner() {
                log_undelivered(&error);
            }
            false
        }
    }
}

pub(super) fn try_send_event(
    event_tx: &Sender<BridgeEvent>,
    event: BridgeEvent,
) -> Result<(), TrySendError<BridgeEvent>> {
    if replaced_by_newer(&event) && relay_is_behind(event_tx) {
        return Err(TrySendError::Full(event));
    }
    event_tx.try_send(event)
}

fn send_snapshot_event(
    event_tx: &Sender<BridgeEvent>,
    state: &BridgeState,
    include_tree: bool,
) -> bool {
    // Drop stale snapshot updates when the consumer is behind; next snapshot will replace it.
    if relay_is_behind(event_tx) {
        return false;
    }
    try_send_event(
        event_tx,
        BridgeEvent::Snapshot(Box::new(state.snapshot(include_tree))),
    )
    .is_ok()
}

fn flush_pending_search_results_event(
    event_tx: &Sender<BridgeEvent>,
    pending_search_results: &mut Option<BridgeSearchResultsFrame>,
) -> bool {
    let Some(frame) = pending_search_results.take() else {
        return false;
    };

    match try_send_event(event_tx, BridgeEvent::SearchResults(Box::new(frame))) {
        Ok(()) => true,
        Err(TrySendError::Full(event)) => {
            if let BridgeEvent::SearchResults(frame) = event {
                *pending_search_results = Some(*frame);
            }
            false
        }
        Err(TrySendError::Disconnected(_)) => false,
    }
}

fn scan_tree_emit_interval() -> Duration {
    let interval_ms = std::env::var("FERROUS_BRIDGE_SCAN_TREE_MS")
        .ok()
        .and_then(|raw| raw.parse::<u64>().ok())
        .map_or(250, |v| v.clamp(50, 5000));
    Duration::from_millis(interval_ms)
}

fn scan_tree_emit_min_track_delta() -> usize {
    std::env::var("FERROUS_BRIDGE_SCAN_TREE_MIN_TRACK_DELTA")
        .ok()
        .and_then(|raw| raw.parse::<usize>().ok())
        .map_or(256, |v| v.clamp(16, 50_000))
}

fn command_requires_tree_rebuild(cmd: &BridgeCommand, current_sort_mode: LibrarySortMode) -> bool {
    match cmd {
        BridgeCommand::Settings(BridgeSettingsCommand::SetLibrarySortMode(mode)) => {
            *mode != current_sort_mode
        }
        BridgeCommand::Settings(BridgeSettingsCommand::LoadFromDisk)
        // Show in Library rebuilds the tree once it found the track; see
        // `commands::finish_pending_reveal`.
        | BridgeCommand::Library(BridgeLibraryCommand::SetNodeExpanded { .. }) => true,
        _ => false,
    }
}

fn command_tree_rebuild_delay(cmd: &BridgeCommand) -> Option<Duration> {
    match cmd {
        BridgeCommand::Library(BridgeLibraryCommand::ApplyAlbumArt { .. }) => {
            Some(Duration::from_millis(350))
        }
        _ => None,
    }
}

#[cfg(feature = "profiling-logs")]
fn current_rss_kb() -> usize {
    let Ok(status) = std::fs::read_to_string("/proc/self/status") else {
        return 0;
    };
    for line in status.lines() {
        if let Some(rest) = line.strip_prefix("VmRSS:") {
            if let Some(num) = rest.split_whitespace().next() {
                if let Ok(v) = num.parse::<usize>() {
                    return v;
                }
            }
        }
    }
    0
}

fn resolve_uniform_year<I>(years: I) -> Option<i32>
where
    I: IntoIterator<Item = Option<i32>>,
{
    let mut resolved = None;
    for year in years {
        let year = year?;
        match resolved {
            Some(existing) if existing != year => return None,
            Some(_) => {}
            None => resolved = Some(year),
        }
    }
    resolved
}

#[cfg(test)]
mod tests {
    use super::config::{save_session_snapshot, save_settings};
    use super::*;
    use crate::library::{LibraryRoot, LibraryTrack};
    use crate::playback::TrackChangeKind;
    use std::path::Path;
    use std::sync::{Mutex, MutexGuard, OnceLock};
    use std::time::Instant;

    fn p(path: &str) -> PathBuf {
        PathBuf::from(path)
    }

    fn library_track(
        path: &str,
        root: &Path,
        artist: &str,
        album: &str,
        year: Option<i32>,
        track_no: Option<u32>,
    ) -> crate::library::LibraryTrack {
        crate::library::LibraryTrack {
            search_tags: crate::library::SearchTags::default(),
            path: p(path),
            root_path: root.to_path_buf(),
            title: String::new(),
            artist: artist.to_string(),
            album: album.to_string(),
            cover_path: String::new(),
            cover_stamp: 0,
            cover_read_at: crate::library::CoverReadAt::default(),
            genre: String::new(),
            year,
            track_no,
            duration_secs: None,
        }
    }

    fn library_root(path: &Path) -> LibraryRoot {
        LibraryRoot {
            path: path.to_path_buf(),
            name: String::new(),
        }
    }

    pub(super) fn test_guard() -> MutexGuard<'static, ()> {
        static TEST_MUTEX: OnceLock<Mutex<()>> = OnceLock::new();
        TEST_MUTEX
            .get_or_init(|| Mutex::new(()))
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    fn error_messages(event_rx: &Receiver<BridgeEvent>) -> Vec<String> {
        event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error.message),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn a_save_that_keeps_failing_the_same_way_is_reported_once() {
        let _config = crate::paths::TestConfigDir::new();
        let settings_path = config::settings_path().expect("settings path");
        let block = || {
            let _ = std::fs::remove_file(&settings_path);
            // Nothing can be renamed over a directory.
            std::fs::create_dir_all(&settings_path).expect("block the settings");
        };
        let settings = BridgeSettings::default();
        let (event_tx, event_rx) = unbounded();
        let mut reported = None;

        // Each attempt uses a temporary file with a new name.
        block();
        for _ in 0..3 {
            assert!(!report_save(
                save_settings(&settings),
                &mut reported,
                &event_tx
            ));
        }
        let messages = error_messages(&event_rx);
        assert_eq!(messages.len(), 1, "{messages:?}");

        // Once a save succeeds, the next failure is shown again.
        std::fs::remove_dir(&settings_path).expect("unblock the settings");
        assert!(report_save(
            save_settings(&settings),
            &mut reported,
            &event_tx
        ));
        block();
        assert!(!report_save(
            save_settings(&settings),
            &mut reported,
            &event_tx
        ));
        assert_eq!(error_messages(&event_rx), messages);
        std::fs::remove_dir(&settings_path).expect("unblock the settings");
    }

    #[test]
    fn a_settings_link_that_cannot_be_followed_is_kept_and_the_failed_save_is_shown() {
        let _config = crate::paths::TestConfigDir::new();
        let settings_path = config::settings_path().expect("settings path");
        let config_dir = settings_path.parent().expect("config dir");
        let target = config_dir.join("dotfiles").join("settings.txt");
        std::fs::create_dir_all(config_dir).expect("create the config dir");
        std::os::unix::fs::symlink(&target, &settings_path).expect("link the settings");
        let settings = BridgeSettings::default();
        let (event_tx, event_rx) = unbounded();
        let mut reported = None;

        assert!(!report_save(
            save_settings(&settings),
            &mut reported,
            &event_tx
        ));
        let errors: Vec<BridgeError> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error),
                _ => None,
            })
            .collect();
        assert_eq!(errors.len(), 1, "{errors:?}");
        // The title says what couldn't be saved; the system's text, apart,
        // says why, for Recent Issues' detail line.
        assert_eq!(errors[0].message, "Settings couldn\u{2019}t be saved");
        assert_eq!(errors[0].subject, settings_path.display().to_string());
        assert!(
            errors[0].detail.starts_with(&format!(
                "{} links to {}, which cannot be reached: ",
                settings_path.display(),
                target.display(),
            )),
            "{errors:?}"
        );
        assert!(
            errors[0]
                .logged_message()
                .starts_with("Settings couldn\u{2019}t be saved: "),
            "the log has both, as before"
        );
        assert_eq!(
            std::fs::read_link(&settings_path).expect("the link is kept"),
            target
        );

        // Once the target is back, saves reach it through the link again.
        std::fs::create_dir(target.parent().expect("dotfiles")).expect("restore the dotfiles");
        std::fs::write(&target, "").expect("restore the target");
        assert!(report_save(
            save_settings(&settings),
            &mut reported,
            &event_tx
        ));
        assert_eq!(
            std::fs::read_link(&settings_path).expect("the link is kept"),
            target
        );
        assert_eq!(
            std::fs::read_to_string(&target).expect("read the target"),
            config::format_settings_text(&settings)
        );
    }

    #[test]
    fn library_view_state_keeps_offsets_into_rows_taller_than_the_default() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = unbounded();
        let mut set_offset = |anchor_offset: f32| {
            runtime.handle_wake(
                BridgeLoopWake::Command(BridgeCommand::Library(
                    BridgeLibraryCommand::SetViewState {
                        selection_key: String::new(),
                        anchor_key: "album|/music|Artist|Album".to_string(),
                        anchor_offset,
                    },
                )),
                &event_tx,
            );
            runtime.state.library_view_anchor_offset
        };
        // Rows follow the font size, so the view's top can be well over
        // 24 pixels into the row at it.
        assert!((set_offset(40.0) - 40.0).abs() < f32::EPSILON);
        assert!((set_offset(-40.0) + 40.0).abs() < f32::EPSILON);
        assert!((set_offset(1e9) - MAX_LIBRARY_VIEW_ANCHOR_OFFSET).abs() < f32::EPSILON);
        assert!(set_offset(f32::NAN).abs() < f32::EPSILON);
    }

    #[test]
    fn a_stopped_worker_is_reported_once_and_does_not_wake_the_loop_again() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        // The import results channel closes, as when the worker thread ends.
        let (results_tx, results_rx) = unbounded();
        drop(results_tx);
        runtime.imports.results = results_rx;
        let (cmd_tx, cmd_rx) = unbounded();
        let (event_tx, event_rx) = unbounded();
        // A closed channel left in the loop's `select!` is ready on every
        // pass, so it would win about half of the passes that take these.
        for _ in 0..64 {
            cmd_tx.send(BridgeCommand::RequestSnapshot).unwrap();
        }
        cmd_tx.send(BridgeCommand::Shutdown).unwrap();

        runtime.run(&cmd_rx, &event_tx);

        assert_eq!(runtime.stopped_worker_wakes, 1);
        let errors = error_messages(&event_rx);
        let reports = errors
            .iter()
            .filter(|message| {
                message.starts_with("Adding files to the queue stopped unexpectedly.")
            })
            .count();
        assert_eq!(reports, 1, "{errors:?}");
    }

    /// The answer to a Find in Queue query, from the search worker, with
    /// the loop's other workers cut off.
    fn queue_search_answer(
        runtime: &mut BridgeLoopRuntime,
        event_tx: &Sender<BridgeEvent>,
        event_rx: &Receiver<BridgeEvent>,
        seq: u32,
        query: &str,
    ) -> QueueSearchFrame {
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::QueueSearch {
                seq,
                query: query.to_string(),
            }),
            event_tx,
        );
        let (_cmd_tx, cmd_rx) = unbounded();
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            if let Some(frame) = event_rx.try_iter().find_map(|event| match event {
                BridgeEvent::QueueSearchResults(frame) if frame.seq == seq => Some(frame),
                _ => None,
            }) {
                return frame;
            }
            assert!(Instant::now() < deadline, "the queue search was answered");
            let wake = runtime.wait_for_wake(&cmd_rx);
            runtime.handle_wake(wake, event_tx);
        }
    }

    #[test]
    fn find_in_queue_answers_with_the_rows_it_found_and_their_revision() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[Worker::Search]);
        let (event_tx, event_rx) = unbounded();
        runtime.state.queue = [
            "/fixture/a/Song.flac",
            "/fixture/b/Other.flac",
            "/fixture/a/Song.flac",
        ]
        .iter()
        .map(PathBuf::from)
        .collect();
        runtime.state.queue_sync.reset();
        let revision = runtime.state.queue_sync.revision();

        // A file queued twice is found in both of its rows.
        let frame = queue_search_answer(&mut runtime, &event_tx, &event_rx, 3, "song");
        assert_eq!(
            frame,
            QueueSearchFrame {
                seq: 3,
                revision,
                rows: vec![0, 2],
                best: Some(0),
            }
        );
        // After an edit, the rows are those of the queue then.
        runtime.state.queue.remove(0);
        runtime
            .state
            .queue_sync
            .record(QueueEdit::Remove(vec![0]), 2);
        let frame = queue_search_answer(&mut runtime, &event_tx, &event_rx, 4, "song");
        assert_eq!(
            (frame.revision, frame.rows, frame.best),
            (revision + 1, vec![1], Some(1))
        );
        // An empty query finds nothing, and is answered at once.
        let frame = queue_search_answer(&mut runtime, &event_tx, &event_rx, 5, " ");
        assert!(frame.rows.is_empty());
        assert_eq!(frame.best, None);
    }

    /// The next global search frame `found` accepts, running the loop's
    /// wakes for it.
    fn next_search_frame(
        runtime: &mut BridgeLoopRuntime,
        event_tx: &Sender<BridgeEvent>,
        event_rx: &Receiver<BridgeEvent>,
        found: impl Fn(&BridgeSearchResultsFrame) -> bool,
    ) -> BridgeSearchResultsFrame {
        let (_cmd_tx, cmd_rx) = unbounded();
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            if let Some(frame) = event_rx.try_iter().find_map(|event| match event {
                BridgeEvent::SearchResults(frame) if found(&frame) => Some(*frame),
                _ => None,
            }) {
                return frame;
            }
            assert!(Instant::now() < deadline, "a search frame arrived");
            let wake = runtime.wait_for_wake(&cmd_rx);
            runtime.handle_wake(wake, event_tx);
        }
    }

    fn search_labels(frame: &BridgeSearchResultsFrame) -> Vec<&str> {
        frame
            .rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .map(|row| row.label.as_str())
            .collect()
    }

    #[test]
    fn open_search_results_follow_library_changes() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[Worker::Search]);
        let (event_tx, event_rx) = unbounded();
        let root = p("/fixture/music");
        let track = |path: &str, title: &str| {
            let mut track = library_track(
                path,
                &root,
                "Lantern Artist",
                "Harbour Lights",
                Some(2011),
                Some(1),
            );
            track.title = title.to_string();
            Arc::new(track)
        };
        let first = "/fixture/music/Lantern Artist/Harbour Lights/01.flac";
        let second = "/fixture/music/Lantern Artist/Harbour Lights/02.flac";
        let scanned = |removed: Vec<PathBuf>, scan_in_progress: bool| {
            BridgeLoopWake::Library(LibraryEvent {
                changes: crate::library::LibraryChanges {
                    roots: None,
                    upserted: Vec::new(),
                    removed,
                    changed_files: Vec::new(),
                },
                status: crate::library::LibraryStatus {
                    loaded: true,
                    scan_in_progress,
                    ..crate::library::LibraryStatus::default()
                },
                read_after: 0,
                stopped: false,
            })
        };
        runtime.handle_wake(
            BridgeLoopWake::Library(LibraryEvent::with_library(LibrarySnapshot {
                roots: vec![library_root(&root)],
                tracks: vec![track(first, "Signal Fire"), track(second, "Signal Path")],
                ..LibrarySnapshot::default()
            })),
            &event_tx,
        );
        let search = |seq: u32, query: &str| {
            BridgeLoopWake::Command(BridgeCommand::Library(
                BridgeLibraryCommand::SetSearchQuery {
                    limits: [0, 0, 40],
                    seq,
                    query: query.to_string(),
                },
            ))
        };
        runtime.handle_wake(search(1, "signal"), &event_tx);
        let frame = next_search_frame(&mut runtime, &event_tx, &event_rx, |frame| frame.seq == 1);
        assert_eq!(search_labels(&frame), ["Signal Fire", "Signal Path"]);
        assert!(!frame.refresh);

        // Tags saved in the tag editor: the open query is searched again,
        // as the same query.
        let refreshes = gated_refreshes(&mut runtime);
        refreshes.set(&[(&p(first), "Signal Flare")]);
        save(&mut runtime, &refreshes, &[&p(first)], &event_tx);
        accept_refresh(&mut runtime, &refreshes, &event_tx);
        let frame = next_search_frame(&mut runtime, &event_tx, &event_rx, |frame| {
            frame.seq == 1 && search_labels(frame).contains(&"Signal Flare")
        });
        assert!(frame.refresh, "a refresh of the rows shown");
        assert_eq!(search_labels(&frame), ["Signal Flare", "Signal Path"]);

        // A scan found a file removed: its row goes once the scan ends,
        // not batch by batch.
        let sent = runtime.search_revision_sent;
        runtime.handle_wake(scanned(vec![p(second)], true), &event_tx);
        assert_eq!(runtime.search_revision_sent, sent, "not while it scans");
        runtime.handle_wake(scanned(Vec::new(), false), &event_tx);
        let frame = next_search_frame(&mut runtime, &event_tx, &event_rx, |frame| {
            frame.seq == 1 && !search_labels(frame).contains(&"Signal Path")
        });
        assert_eq!(search_labels(&frame), ["Signal Flare"]);
        assert_eq!(frame.totals[2], 1);
    }

    #[test]
    fn queueing_an_album_or_artist_the_library_no_longer_holds_says_so() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = unbounded();
        let root = p("/fixture/music");
        let track = |path: &str| {
            Arc::new(library_track(
                path,
                &root,
                "Lantern Artist",
                "Harbour Lights",
                Some(2011),
                Some(1),
            ))
        };
        runtime.handle_wake(
            BridgeLoopWake::Library(LibraryEvent::with_library(LibrarySnapshot {
                roots: vec![library_root(&root)],
                tracks: vec![track(
                    "/fixture/music/Lantern Artist/Harbour Lights/01.flac",
                )],
                ..LibrarySnapshot::default()
            })),
            &event_tx,
        );
        let _ = error_messages(&event_rx);
        let run = |runtime: &mut BridgeLoopRuntime, command| {
            runtime.handle_wake(
                BridgeLoopWake::Command(BridgeCommand::Library(command)),
                &event_tx,
            );
            apply_next_import_result(runtime, &event_tx);
        };
        // Results shown before the album and the artist were removed.
        let gone_album = || BridgeLibraryCommand::AppendAlbumByKey {
            artist: "artist|/fixture/music|Ember Artist".into(),
            album: "album|/fixture/music|Ember Artist|Cold Rooms".into(),
        };
        for command in [
            gone_album(),
            BridgeLibraryCommand::ReplaceArtistByKey {
                artist: "artist|/fixture/music|Ember Artist".into(),
            },
            BridgeLibraryCommand::QueueItems {
                items: vec![LibraryQueueItem::Album {
                    artist: "artist|/fixture/music|Ember Artist".into(),
                    album: "album|/fixture/music|Ember Artist|Cold Rooms".into(),
                }],
                placement: QueuePlacement::PlayNext,
            },
        ] {
            run(&mut runtime, command);
            assert_eq!(
                error_messages(&event_rx),
                [commands::GONE_SELECTION_MESSAGE]
            );
            assert!(runtime.state.queue.is_empty());
        }
        // One the library holds is queued, without a word.
        run(
            &mut runtime,
            BridgeLibraryCommand::AppendAlbumByKey {
                artist: "artist|/fixture/music|Lantern Artist".into(),
                album: "album|/fixture/music|Lantern Artist|Harbour Lights".into(),
            },
        );
        assert_eq!(error_messages(&event_rx), Vec::<String>::new());
        assert_eq!(runtime.state.queue.len(), 1);
    }

    /// Runs the loop's wakes until the library worker's channel closes,
    /// with the other engines cut off.
    fn run_until_the_library_worker_stops(
        runtime: &mut BridgeLoopRuntime,
        event_tx: &Sender<BridgeEvent>,
    ) {
        cut_off_workers(runtime, &[Worker::Library]);
        let (_cmd_tx, cmd_rx) = unbounded();
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            assert!(Instant::now() < deadline, "the library worker stops");
            let wake = runtime.wait_for_wake(&cmd_rx);
            let stopped = matches!(wake, BridgeLoopWake::WorkerStopped(Worker::Library));
            runtime.handle_wake(wake, event_tx);
            if stopped {
                return;
            }
        }
    }

    #[test]
    fn a_library_that_could_not_be_opened_is_reported_once_not_as_a_crash() {
        let _guard = test_guard();
        // A folder where the database should be cannot be opened (#774).
        let db = crate::paths::test_root().join("bridge-unopenable-library/library.sqlite3");
        std::fs::create_dir_all(&db).expect("folder in the database's place");
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                library_db: Some(db),
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        let (event_tx, event_rx) = unbounded();

        run_until_the_library_worker_stops(&mut runtime, &event_tx);

        let open_error = runtime.state.library_status.last_error.clone();
        assert!(
            open_error
                .as_ref()
                .map(|error| error.diagnostic.as_str())
                .is_some_and(|error| error.contains("could not open the library database")),
            "{open_error:?}"
        );
        let errors = error_messages(&event_rx);
        assert!(
            !errors
                .iter()
                .any(|message| message.contains("stopped unexpectedly")),
            "the worker said why it stopped: {errors:?}"
        );
    }

    #[test]
    fn a_library_worker_that_stops_without_saying_so_is_reported_as_stopped() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        // An error the worker goes on after, and then its thread ends, as
        // when it panics: the error does not say that it stops.
        let (library_tx, library_rx) = unbounded();
        library_tx
            .send(LibraryEvent {
                status: crate::library::LibraryStatus {
                    last_error: Some("could not open the library database".to_string().into()),
                    ..crate::library::LibraryStatus::default()
                },
                ..LibraryEvent::default()
            })
            .unwrap();
        drop(library_tx);
        runtime.library_rx = library_rx;
        let (event_tx, event_rx) = unbounded();

        run_until_the_library_worker_stops(&mut runtime, &event_tx);

        let errors = error_messages(&event_rx);
        assert_eq!(
            errors,
            ["The library stopped unexpectedly. Restart Ferrous to use it again."],
        );
    }

    #[test]
    fn a_stopped_worker_is_restarted_a_few_times_and_then_dropped() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, event_rx) = unbounded();
        for _ in 0..MAX_WORKER_RESTARTS {
            runtime.handle_stopped_worker(Worker::LibraryTree, &event_tx);
            // The new worker builds the tree the old one lost.
            let result = runtime
                .tree_worker
                .results
                .recv_timeout(Duration::from_secs(5))
                .expect("the restarted worker builds the tree");
            assert!(runtime.tree_worker.is_current(&result));
        }
        runtime.handle_stopped_worker(Worker::LibraryTree, &event_tx);

        let errors = error_messages(&event_rx);
        assert_eq!(errors.len(), 4, "{errors:?}");
        assert!(
            errors[..3]
                .iter()
                .all(|message| message.contains("was restarted")),
            "{errors:?}"
        );
        assert!(errors[3].contains("Restart Ferrous"), "{errors:?}");
        // The loop stops listening instead of finding a closed channel.
        assert!(matches!(
            runtime.tree_worker.results.try_recv(),
            Err(crossbeam_channel::TryRecvError::Empty)
        ));
    }

    #[test]
    fn a_panic_on_the_bridge_thread_reaches_the_ui_as_a_failure() {
        let _guard = test_guard();
        let (cmd_tx, cmd_rx) = unbounded();
        let (event_tx, event_rx) = unbounded();
        let (spectral_tx, _spectral_rx) = bounded(4);
        let route = SpectrogramOutputRoute {
            sender: spectral_tx,
            generation: Arc::new(AtomicU64::new(0)),
            stops: Arc::default(),
        };
        cmd_tx.send(BridgeCommand::RequestSnapshot).unwrap();
        crate::panic_guard::test_hooks::panic_at("bridge_command");

        run_bridge_loop(
            &cmd_rx,
            &event_tx,
            BridgeRuntimeOptions::default(),
            route,
            imports::ImportWorker::new(),
        );

        let failure = event_rx
            .try_iter()
            .find_map(|event| match event {
                BridgeEvent::Failed(message) => Some(message),
                _ => None,
            })
            .expect("the failure is reported");
        assert!(
            failure.contains("test panic at bridge_command"),
            "{failure}"
        );
    }

    /// Stop the bridge hearing from the workers the runtime started, all
    /// but those in `keep`.
    ///
    /// The workers answer the commands the runtime sends them at startup,
    /// and the playback polls of its loop, whenever they get to them: on a
    /// busy machine, also after the test has set up the state they report
    /// on. The test's own `handle_wake` or `drain_pending_updates` would
    /// then apply the answer over that state; no quiet period ensures that
    /// none is still to come. A test that needs a worker keeps it and waits
    /// for the answer it needs. A worker answers in order, so its answers
    /// to the startup commands come before that one.
    fn cut_off_workers(runtime: &mut BridgeLoopRuntime, keep: &[Worker]) {
        let cut = |worker| !keep.contains(&worker);
        if cut(Worker::Playback) {
            runtime.playback_rx = never();
        }
        if cut(Worker::Analysis) {
            runtime.analysis_rx = never();
        }
        if cut(Worker::Metadata) {
            runtime.metadata_rx = never();
        }
        if cut(Worker::Library) {
            runtime.library_rx = never();
        }
        if cut(Worker::Search) {
            runtime.search_results_rx = never();
            runtime.queue_search_results_rx = never();
        }
        if cut(Worker::ApplyAlbumArt) {
            runtime.apply_album_art_rx = never();
        }
        if cut(Worker::LastFm) {
            runtime.lastfm_rx = never();
        }
    }

    #[test]
    fn heartbeat_snapshots_share_queue_metadata_and_preserve_old_values() {
        let mut state = BridgeState::default();
        let path = PathBuf::from("/fixture/song.flac");
        Arc::make_mut(&mut state.queue_details).insert(
            path.clone(),
            IndexedTrack {
                search_tags: crate::library::SearchTags::default(),
                title: "Before".into(),
                artist: String::new(),
                album: String::new(),
                cover_path: String::new(),
                cover_stamp: 0,
                cover_read_at: crate::library::CoverReadAt::default(),
                genre: String::new(),
                year: None,
                track_no: None,
                duration_secs: Some(10.0),
            },
        );
        let first = state.snapshot(false);
        let second = state.snapshot(false);
        assert!(Arc::ptr_eq(&first.queue_details, &second.queue_details));
        assert!(Arc::ptr_eq(&first.queue_details, &state.queue_details));
        Arc::make_mut(&mut state.queue_details)
            .get_mut(&path)
            .expect("fixture track")
            .title = "After".into();
        assert_eq!(first.queue_details[&path].title, "Before");
        assert_eq!(state.snapshot(false).queue_details[&path].title, "After");
    }

    #[test]
    fn initial_restore_skips_queue_detail_sync_until_library_is_loaded() {
        let mut state = BridgeState {
            queue: vec![p("/music/a.flac")],
            ..BridgeState::default()
        };
        assert!(!should_sync_queue_details_on_initial_restore(&state));

        state.library = Arc::new(LibrarySnapshot {
            tracks: crate::library::shared_tracks(vec![LibraryTrack {
                search_tags: crate::library::SearchTags::default(),
                path: p("/music/a.flac"),
                ..LibraryTrack::default()
            }]),
            ..LibrarySnapshot::default()
        });
        assert!(should_sync_queue_details_on_initial_restore(&state));
    }

    #[test]
    fn default_test_runtime_ignores_persisted_session_snapshot() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        save_session_snapshot(&SessionSnapshot {
            queue: [p("/music/a.flac")].into(),
            selected_queue_index: Some(0),
            current_queue_index: Some(0),
            current_path: Some(p("/music/a.flac")),
            ..SessionSnapshot::default()
        })
        .expect("save the session");

        let runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);

        assert!(
            !runtime.persisted_state_enabled,
            "unit-test runtimes must not restore state written by earlier tests"
        );
        assert!(runtime.state.queue.is_empty());
        assert!(runtime.state.selected_queue_index.is_none());
        assert!(runtime.state.playback.current.is_none());
    }

    #[test]
    fn a_session_restores_the_stopped_occurrence_of_a_repeated_track() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let dir = crate::paths::config_dir().expect("fixture directory");
        std::fs::create_dir_all(&dir).expect("fixture directory");
        let [a, b, c] = ["a.wav", "b.wav", "c.wav"].map(|name| dir.join(name));
        for path in [&a, &b, &c] {
            write_tone_wav(path, 10_000);
        }
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        (runtime.playback, runtime.playback_rx) =
            PlaybackEngine::on_test_output(runtime.analysis.sender());
        let (event_tx, _events) = unbounded();
        replace_queue(
            &mut runtime,
            &[a.clone(), b, a.clone(), c.clone()],
            &event_tx,
        );
        queue_command(&mut runtime, BridgeQueueCommand::PlayAt(2));
        let deadline = Instant::now() + Duration::from_secs(10);
        let wait_for = |runtime: &mut BridgeLoopRuntime, state| {
            while runtime.state.playback.state != state {
                let event = runtime
                    .playback_rx
                    .recv_deadline(deadline)
                    .expect("playback");
                runtime.handle_playback_event(event, &event_tx);
            }
        };
        wait_for(&mut runtime, PlaybackState::Playing);
        runtime.playback.command(PlaybackCommand::Stop);
        wait_for(&mut runtime, PlaybackState::Stopped);

        let check_restore = |state: &BridgeState, row| {
            save_session_snapshot(&session_snapshot_for_state(state)).expect("save");
            let session = load_session_snapshot().expect("load");
            let (engine, events) = PlaybackEngine::on_test_output(unbounded().0);
            let mut reopened = BridgeState::default();
            apply_session_restore(&mut reopened, &engine, session.as_ref());
            let change = || loop {
                if let PlaybackEvent::TrackChanged {
                    path, queue_index, ..
                } = events.recv_deadline(deadline).expect("track change")
                {
                    break (path, queue_index);
                }
            };
            assert_eq!(change(), (a.clone(), row));
            engine.command(PlaybackCommand::Next);
            assert_eq!(change(), (c.clone(), row + 1));
        };
        check_restore(&runtime.state, 2);
        // Move B to the end while stopped. Save before the engine replies.
        queue_command(&mut runtime, BridgeQueueCommand::Move { from: 1, to: 3 });
        check_restore(&runtime.state, 1);
    }

    #[test]
    fn quitting_saves_repeat_and_shuffle_before_playback_replies() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        let (event_tx, _event_rx) = unbounded();
        for command in [
            BridgePlaybackCommand::SetRepeatMode(RepeatMode::All),
            BridgePlaybackCommand::SetRepeatMode(RepeatMode::One),
            BridgePlaybackCommand::SetShuffle(true),
        ] {
            runtime.handle_command(BridgeCommand::Playback(command), &event_tx);
        }
        // Only the first command's reply has reached the bridge at quit.
        runtime.handle_playback_event(
            PlaybackEvent::Snapshot(PlaybackSnapshot {
                repeat_mode: RepeatMode::All,
                ..PlaybackSnapshot::default()
            }),
            &event_tx,
        );
        assert!(runtime.shutdown(&event_tx));
        let saved = load_session_snapshot().expect("load").expect("session");
        assert_eq!(
            (saved.repeat_mode, saved.shuffle_enabled),
            (RepeatMode::One, true)
        );
    }

    #[test]
    fn a_paused_track_saves_its_position_and_a_playing_one_waits_for_the_interval() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        let (event_tx, event_rx) = unbounded();
        let stamp = crate::playback::FileStamp {
            size: 10,
            modified_ns: 20,
        };
        let saved_position = || {
            let path = config::session_path().expect("session path");
            let text = std::fs::read_to_string(path).expect("read the session");
            config::parse_session_text(&text)
                .expect("parse the session")
                .position
                .map(|saved| (saved.position, saved.file))
        };
        let persist_now = |runtime: &mut BridgeLoopRuntime| {
            runtime.flags.session_dirty = true;
            runtime.last_session_save = Instant::now()
                .checked_sub(Duration::from_secs(3))
                .expect("an earlier instant");
            runtime.maybe_persist();
            runtime.settle_persistence(&event_tx);
        };
        runtime.state.queue = vec![p("/music/a.flac")];
        runtime.state.playback.current = Some(p("/music/a.flac"));
        runtime.state.playback.current_queue_index = Some(0);
        runtime.state.playback.current_file = Some(stamp);
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.state.playback.position = Duration::from_secs(5);
        persist_now(&mut runtime);
        assert_eq!(saved_position(), Some((Duration::from_secs(5), stamp)));

        // Playing on: not saved again until the interval has passed.
        runtime.state.playback.position = Duration::from_secs(9);
        persist_now(&mut runtime);
        assert_eq!(saved_position(), Some((Duration::from_secs(5), stamp)));
        runtime.last_position_save = Instant::now()
            .checked_sub(config::PLAYING_POSITION_SAVE_INTERVAL)
            .expect("an earlier instant");
        persist_now(&mut runtime);
        assert_eq!(saved_position(), Some((Duration::from_secs(9), stamp)));

        // A pause saves where it paused.
        runtime.state.playback.state = PlaybackState::Paused;
        runtime.state.playback.position = Duration::from_secs(11);
        persist_now(&mut runtime);
        assert_eq!(saved_position(), Some((Duration::from_secs(11), stamp)));

        runtime.state.playback.state = PlaybackState::Stopped;
        persist_now(&mut runtime);
        assert_eq!(saved_position(), None);
        assert!(!runtime.flags.session_dirty);
        assert_eq!(error_messages(&event_rx), Vec::<String>::new());
    }

    #[test]
    fn a_startup_read_failure_protects_each_original_through_periodic_and_quit_saves() {
        use std::fs;

        let _guard = test_guard();
        for (settings_failed, session_failed) in [(true, true), (true, false), (false, true)] {
            let _config = crate::paths::TestConfigDir::new();
            let settings = config::settings_path().expect("settings path");
            let session = config::session_path().expect("session path");
            let originals = [
                (&settings, "future_key=keep\n", settings_failed),
                (&session, r#"{"queue":["one.flac"]}"#, session_failed),
            ];
            fs::create_dir_all(settings.parent().expect("folder")).expect("create folder");
            for (path, text, failed) in originals {
                // A directory fails to read even under a privileged test runner.
                if failed {
                    fs::create_dir(path).expect("block the read");
                } else {
                    fs::write(path, text).expect("save original");
                }
            }
            let (tx, rx) = unbounded();
            let mut options = BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            };
            send_window_layout(&mut options, &tx);
            let mut runtime = BridgeLoopRuntime::new(options, None);
            runtime.emit_initial_snapshot(&tx);
            for (path, text, failed) in originals {
                if failed {
                    fs::remove_dir(path).expect("unblock the read");
                    fs::write(path, text).expect("restore original");
                }
            }
            let check = || {
                for (path, text, failed) in originals {
                    assert_eq!(
                        fs::read_to_string(path).expect("read") == text,
                        failed,
                        "{path:?}"
                    );
                }
            };
            runtime.state.queue = vec![p("new.flac")];
            runtime.flags.settings_dirty = true;
            runtime.flags.session_dirty = true;
            runtime.last_settings_save = Instant::now() - Duration::from_secs(3);
            runtime.last_session_save = runtime.last_settings_save;
            runtime.maybe_persist();
            runtime.settle_persistence(&tx);
            check();
            assert_eq!(
                error_messages(&rx).len(),
                usize::from(settings_failed) + usize::from(session_failed)
            );

            runtime.save_state_for_quit(1, &tx);
            runtime.settle_persistence(&tx);
            let failure = rx
                .try_iter()
                .find_map(|event| match event {
                    BridgeEvent::StateSaved {
                        result: Err(failure),
                        ..
                    } => Some(failure),
                    _ => None,
                })
                .expect("quit explains the failure");
            assert_eq!(
                (failure.settings, failure.queue),
                (settings_failed, session_failed)
            );
            assert!(!runtime.shutdown(&tx));
            check();
        }
    }

    #[test]
    fn an_invalid_session_is_kept_until_moved_aside() {
        use std::fs;

        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let session = config::session_path().expect("session path");
        let folder = session.parent().expect("folder");
        fs::create_dir_all(folder).expect("create folder");
        let settings = config::settings_path().expect("settings path");
        fs::write(&settings, [0xff]).expect("unreadable settings");
        // Skipping the null row would cue C instead of B and lose the Play Next mark.
        let invalid = r#"{
            "queue":["a.flac",null,"b.flac","c.flac"],
            "current_path":"b.flac","current_queue_index":2,"play_next":[3]
        }"#;
        fs::write(&session, invalid).expect("invalid session");
        let (tx, _rx) = unbounded();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        assert!(runtime.state.queue.is_empty());
        assert!(!runtime.flush_persistence(&tx));
        assert_eq!(fs::read_to_string(&session).expect("original"), invalid);
        let backup = folder.with_extension("backup");
        fs::rename(folder, &backup).expect("move the config folder aside");
        assert!(runtime.flush_persistence(&tx));
        replace_queue(&mut runtime, &[p("new.flac")], &tx);
        assert!(runtime.shutdown(&tx));
        assert!(settings.is_file());
        assert_eq!(
            fs::read_to_string(backup.join("session.json")).expect("original"),
            invalid
        );
        assert_eq!(
            fs::read(backup.join("settings.txt")).expect("original"),
            [0xff]
        );
        fs::remove_dir_all(backup).expect("clean up the fixture backup");
        assert!(fs::read_to_string(session)
            .expect("new session")
            .contains("new.flac"));
    }

    #[test]
    fn saves_wait_off_the_bridge_thread_and_quitting_waits_for_them() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        // As on storage that does not answer.
        runtime.persist = persist::stalled_worker();
        let (event_tx, event_rx) = unbounded();
        runtime.state.queue = vec![p("/music/a.flac")];
        runtime.flags.session_dirty = true;
        runtime.last_session_save = Instant::now()
            .checked_sub(Duration::from_secs(3))
            .expect("an earlier instant");
        // The loop hands the session over and goes on.
        runtime.maybe_persist();
        assert!(!config::session_path().expect("session path").exists());

        // Quitting is answered only once the saves have landed.
        runtime.handle_command(BridgeCommand::SaveState(5), &event_tx);
        assert!(!event_rx
            .try_iter()
            .any(|event| matches!(event, BridgeEvent::StateSaved { .. })));
        persist::STALL_GATE.0.send(()).expect("open");
        persist::STALL_GATE.0.send(()).expect("open");
        runtime.settle_persistence(&event_tx);
        let answers: Vec<_> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::StateSaved { request_id, result } => Some((request_id, result)),
                _ => None,
            })
            .collect();
        assert_eq!(answers, vec![(5, Ok(()))]);
        let text = std::fs::read_to_string(config::session_path().expect("session path"))
            .expect("the session");
        assert_eq!(
            *config::parse_session_text(&text).expect("parse").queue,
            [p("/music/a.flac")]
        );
    }

    fn lastfm_connected_as(username: &str) -> LastFmEvent {
        LastFmEvent::State(Box::new(crate::lastfm::RuntimeState {
            username: username.to_string(),
            ..crate::lastfm::RuntimeState::default()
        }))
    }

    #[test]
    fn a_runtime_that_does_not_persist_state_does_not_save_a_new_lastfm_username() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = unbounded();

        runtime.handle_lastfm_event(lastfm_connected_as("tester"), &event_tx);
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);

        assert_eq!(
            runtime.state.settings.integrations.lastfm_username,
            "tester"
        );
        assert!(!config::settings_path().expect("settings path").exists());
    }

    #[test]
    fn a_new_lastfm_username_is_saved_at_once_and_a_failed_save_is_shown_and_retried() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        let (event_tx, event_rx) = unbounded();
        let settings_path = config::settings_path().expect("settings path");
        let saved_username = || {
            let text = std::fs::read_to_string(&settings_path).expect("read the settings");
            let mut settings = BridgeSettings::default();
            config::parse_settings_text(&mut settings, &text);
            settings.integrations.lastfm_username
        };

        // Without waiting for the periodic save.
        runtime.last_settings_save = Instant::now();
        runtime.handle_lastfm_event(lastfm_connected_as("first"), &event_tx);
        assert_eq!(runtime.next_settings_save_delay(), Some(Duration::ZERO));
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        assert_eq!(saved_username(), "first");
        assert!(!runtime.flags.settings_dirty);
        assert_eq!(error_messages(&event_rx), Vec::<String>::new());

        // Nothing can be renamed over a directory.
        std::fs::remove_file(&settings_path).expect("remove the settings");
        std::fs::create_dir(&settings_path).expect("block the settings");
        runtime.handle_lastfm_event(lastfm_connected_as("second"), &event_tx);
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        let messages = error_messages(&event_rx);
        assert_eq!(messages.len(), 1, "{messages:?}");
        assert_eq!(messages, ["Settings couldn\u{2019}t be saved"]);
        assert!(runtime.flags.settings_dirty);
        assert_eq!(
            runtime.flags.settings_save_timing,
            SettingsSaveTiming::Periodic
        );

        // The periodic save tries again.
        std::fs::remove_dir(&settings_path).expect("unblock the settings");
        runtime.last_settings_save = Instant::now() - Duration::from_secs(3);
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        assert_eq!(saved_username(), "second");
        assert!(!runtime.flags.settings_dirty);
    }

    fn wait_for_snapshot_matching<F>(
        bridge: &FrontendBridgeHandle,
        timeout: Duration,
        predicate: F,
    ) -> Option<BridgeSnapshot>
    where
        F: Fn(&BridgeSnapshot) -> bool,
    {
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            if let Some(BridgeEvent::Snapshot(snapshot)) =
                bridge.recv_timeout(Duration::from_millis(30))
            {
                if predicate(&snapshot) {
                    return Some(*snapshot);
                }
            }
            while let Some(event) = bridge.try_recv() {
                if let BridgeEvent::Snapshot(snapshot) = event {
                    if predicate(&snapshot) {
                        return Some(*snapshot);
                    }
                }
            }
        }
        None
    }

    #[test]
    fn a_new_window_layout_is_kept_and_saved_and_an_unchanged_one_is_not() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(32);
        let layout = WindowLayout {
            maximized: true,
            sidebar_width_ratio: Some(0.3),
            ..WindowLayout::default()
        };
        for (sent, dirty) in [(layout, true), (layout, false)] {
            runtime.flags.settings_dirty = false;
            runtime.handle_command(
                BridgeCommand::Settings(BridgeSettingsCommand::SetWindowLayout(sent)),
                &event_tx,
            );
            assert_eq!(runtime.state.settings.window, layout);
            assert_eq!(runtime.flags.settings_dirty, dirty);
        }
    }

    #[test]
    fn snapshots_count_the_volume_requests_the_ui_sent() {
        let _guard = test_guard();
        // Reading the settings again reads a config of the test's own.
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(32);
        let start = runtime.state.snapshot(false).volume_requests_taken;
        // Each request counts, of playback or of the settings, also one that
        // sends the volume there is already, so the UI can tell the snapshot
        // that reflects its latest request.
        for (taken, command) in (1..).zip([
            BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(0.0)),
            BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(0.0)),
            BridgeCommand::Settings(BridgeSettingsCommand::SetVolume(0.6)),
        ]) {
            runtime.handle_command(command, &event_tx);
            let snapshot = runtime.state.snapshot(false);
            assert_eq!(snapshot.volume_requests_taken, start + taken);
        }
        assert!((runtime.state.snapshot(false).settings.volume - 0.6).abs() < 1e-6);
        // The bridge's own volume commands, as when it reads the settings
        // again, are no request of the UI's.
        runtime.handle_command(
            BridgeCommand::Settings(BridgeSettingsCommand::LoadFromDisk),
            &event_tx,
        );
        assert_eq!(
            runtime.state.snapshot(false).volume_requests_taken,
            start + 3
        );
    }

    #[test]
    fn new_queue_column_widths_are_kept_and_saved_and_unchanged_ones_are_not() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(32);
        // A newer build's column, which this one keeps.
        runtime
            .state
            .settings
            .queue_columns
            .other_entries
            .push("genre:90".to_string());
        let widths = QueueColumnWidths {
            artist: Some(220),
            ..QueueColumnWidths::default()
        };
        for (generation, (sent, dirty)) in (1..).zip([
            (widths, true),
            (widths, false),
            (QueueColumnWidths::default(), true),
        ]) {
            runtime.flags.settings_dirty = false;
            runtime.handle_command(
                BridgeCommand::Settings(BridgeSettingsCommand::SetQueueColumnWidths {
                    widths: sent,
                    generation,
                }),
                &event_tx,
            );
            assert_eq!(runtime.state.settings.queue_columns.widths, sent);
            assert_eq!(runtime.flags.settings_dirty, dirty);
            // The snapshot tells the UI which request it reflects, also when
            // the widths did not change.
            assert_eq!(
                runtime.state.snapshot(false).queue_column_widths_generation,
                generation
            );
            assert_eq!(
                runtime.state.settings.queue_columns.other_entries,
                vec!["genre:90".to_string()]
            );
        }
    }

    #[test]
    fn changed_keyboard_shortcuts_are_saved_at_once_and_a_failed_save_is_shown_and_retried() {
        let _guard = test_guard();
        let _config = crate::paths::TestConfigDir::new();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                persisted_state_enabled: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        let (event_tx, event_rx) = unbounded();
        let settings_path = config::settings_path().expect("settings path");
        let saved_text = || std::fs::read_to_string(&settings_path).expect("read the settings");
        let shortcuts = |entries: &[(&str, &str)]| {
            KeyboardShortcuts::from_entries(
                entries
                    .iter()
                    .map(|(id, sequences)| ((*id).to_string(), (*sequences).to_string())),
            )
            .expect("valid shortcuts")
        };
        let send = |runtime: &mut BridgeLoopRuntime, sent: &KeyboardShortcuts, generation| {
            runtime.handle_command(
                BridgeCommand::Settings(BridgeSettingsCommand::SetKeyboardShortcuts {
                    shortcuts: sent.clone(),
                    generation,
                }),
                &event_tx,
            );
        };
        // A newer build's line, which this one keeps.
        runtime
            .state
            .settings
            .unknown_lines
            .push("future_key=1".to_string());

        // Without waiting for the periodic save.
        runtime.last_settings_save = Instant::now();
        let first = shortcuts(&[("play_pause", "Media Play; Space"), ("stop", "")]);
        send(&mut runtime, &first, 1);
        assert_eq!(runtime.next_settings_save_delay(), Some(Duration::ZERO));
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        let text = saved_text();
        assert!(
            text.contains("\nshortcut.play_pause=Media Play; Space\nshortcut.stop=\n"),
            "{text}"
        );
        assert!(text.contains("\nfuture_key=1\n"), "{text}");
        assert!(!runtime.flags.settings_dirty);
        assert_eq!(error_messages(&event_rx), Vec::<String>::new());
        // The snapshot tells the UI which request it reflects.
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.keyboard_shortcuts_generation, 1);
        assert_eq!(snapshot.settings.keyboard_shortcuts, first);

        // The same set again is not saved again, but its generation is
        // taken.
        send(&mut runtime, &first, 2);
        assert!(!runtime.flags.settings_dirty);
        assert_eq!(
            runtime.state.snapshot(false).keyboard_shortcuts_generation,
            2
        );

        // Nothing can be renamed over a directory.
        std::fs::remove_file(&settings_path).expect("remove the settings");
        std::fs::create_dir(&settings_path).expect("block the settings");
        let second = shortcuts(&[("find", "Ctrl+K")]);
        send(&mut runtime, &second, 3);
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        let messages = error_messages(&event_rx);
        assert_eq!(messages.len(), 1, "{messages:?}");
        assert_eq!(messages, ["Settings couldn\u{2019}t be saved"]);
        assert!(runtime.flags.settings_dirty);
        assert_eq!(
            runtime.flags.settings_save_timing,
            SettingsSaveTiming::Periodic
        );

        // The periodic save tries again; every default is left out.
        std::fs::remove_dir(&settings_path).expect("unblock the settings");
        runtime.last_settings_save = Instant::now() - Duration::from_secs(3);
        runtime.maybe_persist();
        runtime.settle_persistence(&event_tx);
        let text = saved_text();
        assert!(text.contains("\nshortcut.find=Ctrl+K\n"), "{text}");
        assert_eq!(text.matches("shortcut.").count(), 1, "{text}");
        assert!(!runtime.flags.settings_dirty);
        let mut reread = BridgeSettings::default();
        config::parse_settings_text(&mut reread, &text);
        assert_eq!(reread.keyboard_shortcuts, second);
    }

    #[test]
    fn switch_commands_update_their_setting_and_mark_it_for_persistence() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(32);
        // A switch's command and the setting it sets.
        type Switch = (
            fn(bool) -> BridgeSettingsCommand,
            fn(&BridgeSettings) -> bool,
        );
        let switches: [Switch; 7] = [
            (BridgeSettingsCommand::SetShowLevelMeter, |settings| {
                settings.display.show_level_meter
            }),
            (
                BridgeSettingsCommand::SetSpectrogramFrequencyCap,
                |settings| settings.display.spectrogram_frequency_cap,
            ),
            (
                BridgeSettingsCommand::SetLastFmShowScrobbleProgress,
                |settings| settings.integrations.lastfm_show_scrobble_progress,
            ),
            (
                BridgeSettingsCommand::SetLastFmNowPlayingShortTracks,
                |settings| settings.integrations.lastfm_now_playing_short_tracks,
            ),
            (
                BridgeSettingsCommand::SetLastFmSendScrobblesAtPlayEnd,
                |settings| settings.integrations.lastfm_send_scrobbles_at_play_end,
            ),
            (BridgeSettingsCommand::SetStretchShortTracks, |settings| {
                settings.display.stretch_short_tracks
            }),
            (
                BridgeSettingsCommand::SetShowFullscreenTitleStrip,
                |settings| settings.display.show_fullscreen_title_strip,
            ),
        ];
        for (command, setting) in switches {
            for on in [false, true] {
                runtime.flags.settings_dirty = false;
                let command = command(on);
                let case = format!("{command:?}");
                runtime.handle_command(BridgeCommand::Settings(command), &event_tx);
                assert_eq!(setting(&runtime.state.settings), on, "{case}");
                assert!(runtime.flags.settings_dirty, "{case}");
            }
        }
    }

    #[test]
    fn a_cut_off_file_is_a_playback_warning_about_the_file() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        let message = "04 - Static.flac ends early. The last FLAC frame is cut off, so \
                       playback stops at 4:02.";
        runtime.handle_analysis_event(
            AnalysisEvent::FileEndsEarly {
                path: PathBuf::from("/music/04 - Static.flac"),
                frames: Some("FLAC"),
                seconds: 242.7,
            },
            &event_tx,
        );
        let Ok(BridgeEvent::Error(error)) = event_rx.try_recv() else {
            panic!("no error was reported");
        };
        assert_eq!(error.category, ErrorCategory::Playback);
        assert_eq!(error.severity, errors::ErrorSeverity::Warning);
        assert_eq!(error.subject, "/music/04 - Static.flac");
        assert_eq!(error.message, message);
    }

    #[test]
    fn pausing_scrobbling_reaches_lastfm_and_is_not_saved() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        runtime.lastfm = lastfm;
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(32);
        assert!(!runtime.state.lastfm_scrobbling_paused);
        for paused in [true, false, true] {
            runtime.flags.settings_dirty = false;
            runtime.handle_command(
                BridgeCommand::Settings(BridgeSettingsCommand::SetLastFmScrobblingPaused(paused)),
                &event_tx,
            );
            assert_eq!(runtime.state.lastfm_scrobbling_paused, paused);
            assert_eq!(
                runtime.state.snapshot(false).lastfm_scrobbling_paused,
                paused
            );
            assert!(!runtime.flags.settings_dirty, "not a setting");
            // Already in effect for Last.fm's next request.
            assert_eq!(runtime.lastfm.is_paused(), paused);
            assert!(commands
                .try_iter()
                .any(|command| matches!(command, LastFmCommand::PauseChanged)));
        }
        assert!(!config::format_settings_text(&runtime.state.settings).contains("paused"));
        drop(runtime);

        // A restart scrobbles again.
        let restarted = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        assert!(!restarted.state.lastfm_scrobbling_paused);
    }

    #[test]
    fn a_new_scrobble_indicator_state_is_sent_at_once_but_listened_time_waits_for_heartbeats() {
        let _guard = test_guard();
        let (lastfm, _commands) = crate::lastfm::test_support::command_handle();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                lastfm: Some((lastfm, never())),
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        // The test sets the playback and Last.fm state itself.
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, _event_rx) = event_channel();
        let track = p("/fixtures/indicator-urgency.flac");
        runtime.state.lastfm.enabled = true;
        runtime.state.lastfm.auth_state = crate::lastfm::AuthState::Connected;
        runtime.state.playback.current = Some(track.clone());
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.state.playback.duration = Duration::from_secs(240);
        runtime.state.metadata.source_path = Some(track.to_string_lossy().into_owned());
        runtime.state.metadata.artist = "Artist".to_string();
        runtime.state.metadata.title = "Track".to_string();

        assert_eq!(
            runtime.pump_bridge_events(&event_tx),
            SnapshotUrgency::Immediate
        );
        assert_eq!(
            runtime.state.scrobble_indicator.state,
            ScrobbleIndicatorState::Listening
        );
        assert_eq!(runtime.state.scrobble_indicator.threshold_ms, 120_000);

        // Listening on changes only the listened time.
        std::thread::sleep(Duration::from_millis(5));
        let before = runtime.state.scrobble_indicator.clone();
        assert_eq!(runtime.pump_bridge_events(&event_tx), SnapshotUrgency::None);
        assert!(runtime.state.scrobble_indicator.listened_ms >= before.listened_ms);
        assert!(runtime.state.scrobble_indicator.same_but_listened(&before));

        // Pausing scrobbling skips the play: a new state.
        runtime.state.lastfm_scrobbling_paused = true;
        assert_eq!(
            runtime.pump_bridge_events(&event_tx),
            SnapshotUrgency::Immediate
        );
        assert_eq!(
            runtime.state.scrobble_indicator.state,
            ScrobbleIndicatorState::Skipped
        );
    }

    /// Until a new track's tags are read, the indicator shows nothing:
    /// whether the track can be scrobbled is not known yet, so a track
    /// without tags never shows as listening (#987). Its tags then decide at
    /// once, and a track played again, which keeps the tags shown, needs no
    /// new read.
    #[test]
    fn the_scrobble_indicator_waits_for_the_tags_of_each_new_track() {
        let _guard = test_guard();
        let (lastfm, _commands) = crate::lastfm::test_support::command_handle();
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                lastfm: Some((lastfm, never())),
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        cut_off_workers(&mut runtime, &[]);
        let (playback_tx, playback_rx) = unbounded();
        runtime.playback_rx = playback_rx;
        let (metadata_tx, metadata_rx) = unbounded();
        runtime.metadata_rx = metadata_rx;
        let (event_tx, _event_rx) = event_channel();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-scrobble-indicator-tags-{}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let (tagged, untagged, other_tagged) =
            (dir.join("01.wav"), dir.join("02.wav"), dir.join("03.wav"));
        crate::metadata::write_tagged_test_wave(&tagged, Some("Title"), Some("Artist"));
        crate::metadata::write_tagged_test_wave(&untagged, None, None);
        crate::metadata::write_tagged_test_wave(&other_tagged, Some("Other"), Some("Artist"));
        runtime.state.lastfm.enabled = true;
        runtime.state.lastfm.auth_state = crate::lastfm::AuthState::Connected;
        let playing = PlaybackSnapshot {
            state: PlaybackState::Playing,
            duration: Duration::from_secs(240),
            ..PlaybackSnapshot::default()
        };
        let mut token = 0;
        let mut change_to = |runtime: &mut BridgeLoopRuntime, path: &Path, kind| {
            token += 1;
            playback_tx
                .send(PlaybackEvent::track_change(
                    path.to_path_buf(),
                    0,
                    kind,
                    token,
                    &playing,
                ))
                .expect("send track change");
            runtime.pump_bridge_events(&event_tx)
        };
        let read_tags = |runtime: &mut BridgeLoopRuntime, path: &Path| {
            metadata_tx
                .send(MetadataEvent::Loaded(Box::new(
                    crate::metadata::load_metadata_for_path(path),
                )))
                .expect("send metadata");
            runtime.pump_bridge_events(&event_tx)
        };
        let shown = |runtime: &BridgeLoopRuntime| {
            let indicator = &runtime.state.scrobble_indicator;
            (indicator.state, indicator.ineligibility)
        };
        let listening = (
            ScrobbleIndicatorState::Listening,
            ScrobbleIneligibility::None,
        );
        let missing_tags = (
            ScrobbleIndicatorState::Ineligible,
            ScrobbleIneligibility::MissingTags,
        );
        let unknown = (ScrobbleIndicatorState::Idle, ScrobbleIneligibility::None);

        // A tagged track plays, and listens once its tags are read.
        change_to(&mut runtime, &tagged, TrackChangeKind::Manual);
        assert_eq!(shown(&runtime), unknown);
        assert_eq!(read_tags(&mut runtime, &tagged), SnapshotUrgency::Immediate);
        assert_eq!(shown(&runtime), listening);

        for kind in [TrackChangeKind::Gapless, TrackChangeKind::Manual] {
            // A track without tags follows. While its tags are on their
            // way, the tags shown are the track before's.
            change_to(&mut runtime, &untagged, kind.clone());
            assert_eq!(shown(&runtime), unknown, "{kind:?}");
            runtime.pump_bridge_events(&event_tx);
            assert_eq!(shown(&runtime), unknown, "{kind:?}");
            assert_eq!(
                read_tags(&mut runtime, &untagged),
                SnapshotUrgency::Immediate
            );
            assert_eq!(shown(&runtime), missing_tags, "{kind:?}");

            // Repeat One plays it again without a new read.
            change_to(&mut runtime, &untagged, TrackChangeKind::Gapless);
            assert_eq!(shown(&runtime), missing_tags, "{kind:?}");

            // A tagged track after it listens as soon as its tags arrive.
            change_to(&mut runtime, &other_tagged, kind.clone());
            assert_eq!(shown(&runtime), unknown, "{kind:?}");
            assert_eq!(
                read_tags(&mut runtime, &other_tagged),
                SnapshotUrgency::Immediate
            );
            assert_eq!(shown(&runtime), listening, "{kind:?}");
            change_to(&mut runtime, &other_tagged, TrackChangeKind::Gapless);
            assert_eq!(shown(&runtime), listening, "{kind:?}");
        }

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn shutdown_queues_an_eligible_scrobble_before_stopping_lastfm() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        runtime.lastfm = lastfm;
        let track = p("/music/last-of-session.flac");
        runtime.state.lastfm.enabled = true;
        runtime.state.lastfm.build_configured = true;
        runtime.state.playback.current = Some(track.clone());
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.state.playback.position_advancing = true;
        // A 40 s track qualifies after 20 s of listening.
        runtime.state.playback.duration = Duration::from_secs(40);
        runtime.state.metadata.source_path = Some(track.to_string_lossy().into_owned());
        runtime.state.metadata.artist = "Artist".to_string();
        runtime.state.metadata.title = "Track".to_string();
        // The last tick came before the play qualified.
        let last_tick = Instant::now()
            .checked_sub(Duration::from_secs(21))
            .expect("monotonic clock is past 21 s");
        events::tick_lastfm_playback_at(
            &runtime.state,
            &runtime.lastfm,
            &mut runtime.lastfm_tracker,
            last_tick,
            1_700_000_000,
        );
        let service = std::thread::spawn(move || {
            let mut received = Vec::new();
            while let Ok(command) = commands.recv_timeout(Duration::from_secs(5)) {
                received.push(match command {
                    LastFmCommand::SendNowPlaying(_) => "now playing",
                    LastFmCommand::QueueScrobble(_) => "scrobble",
                    LastFmCommand::Shutdown(done) => {
                        let _ = done.send(Ok(()));
                        received.push("shutdown");
                        break;
                    }
                    _ => "other",
                });
            }
            received
        });

        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        runtime.shutdown(&event_tx);

        assert_eq!(
            service.join().expect("join Last.fm stand-in"),
            vec!["now playing", "scrobble", "shutdown"]
        );
        assert!(matches!(event_rx.try_recv(), Ok(BridgeEvent::Stopped)));
    }

    #[test]
    fn quitting_while_lastfm_sends_a_scrobble_it_saved_does_not_wait_for_the_network() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        let dir = crate::paths::test_root().join("quit-while-sending-a-saved-scrobble");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture folder");
        let (transport, network) = crate::lastfm::test_support::BlockingTransport::new();
        let (lastfm, lastfm_events) =
            crate::lastfm::test_support::spawn_connected(transport, dir.join("lastfm_queue.json"));
        // The test hands the bridge Last.fm's events itself, in order.
        runtime.lastfm = lastfm.clone();

        lastfm.command(LastFmCommand::QueueScrobble(crate::lastfm::ScrobbleEntry {
            account: String::new(),
            artist: "Artist".to_string(),
            track: "Track".to_string(),
            album: String::new(),
            track_number: None,
            duration_seconds: Some(200),
            timestamp_utc: 1_700_000_000,
        }));
        // The scrobble is saved, then its request waits for the network.
        network
            .started
            .recv_timeout(Duration::from_secs(5))
            .expect("the scrobble's request starts");
        assert!(dir.join("lastfm_queue.json").is_file());

        // Quitting before the bridge has heard of the save waits for it...
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(1)),
            &event_tx,
        );
        let state_saved = |event_rx: &Receiver<BridgeEvent>| {
            event_rx.try_iter().find_map(|event| match event {
                BridgeEvent::StateSaved { request_id, result } => Some((request_id, result)),
                _ => None,
            })
        };
        assert_eq!(state_saved(&event_rx), None);
        // ...and the save's confirmation settles it, while the request still
        // waits: no deadline, no dialog.
        for event in lastfm_events.try_iter() {
            runtime.handle_wake(BridgeLoopWake::LastFm(event), &event_tx);
        }
        assert_eq!(state_saved(&event_rx), Some((1, Ok(()))));
        assert_eq!(network.answered(), 0, "the request still waits");
        runtime.expire_quit_save(Instant::now() + QUIT_SAVE_LASTFM_TIMEOUT, &event_tx);
        assert_eq!(state_saved(&event_rx), None, "nothing is reported lost");

        network.release.send(()).expect("release the request");
        let _ = lastfm.shutdown(Duration::from_secs(5));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn quitting_while_lastfm_sends_a_scrobble_it_could_not_save_reports_the_loss() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        let dir = crate::paths::test_root().join("quit-while-scrobbling");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture folder");
        // A file where the queue's folder should be: every save fails.
        let blocked_folder = dir.join("config");
        std::fs::write(&blocked_folder, b"").expect("blocking file");
        let (transport, network) = crate::lastfm::test_support::BlockingTransport::new();
        let (lastfm, lastfm_events) = crate::lastfm::test_support::spawn_connected(
            transport,
            blocked_folder.join("lastfm_queue.json"),
        );
        runtime.lastfm = lastfm.clone();
        runtime.lastfm_rx = lastfm_events.clone();
        let state_saved = |event_rx: &Receiver<BridgeEvent>| {
            event_rx.try_iter().find_map(|event| match event {
                BridgeEvent::StateSaved { request_id, result } => Some((request_id, result)),
                _ => None,
            })
        };

        lastfm.command(LastFmCommand::QueueScrobble(crate::lastfm::ScrobbleEntry {
            account: String::new(),
            artist: "Artist".to_string(),
            track: "Track".to_string(),
            album: String::new(),
            track_number: None,
            duration_seconds: Some(200),
            timestamp_utc: 1_700_000_000,
        }));
        // The failed save is told, then the scrobble's request waits for
        // the network.
        network
            .started
            .recv_timeout(Duration::from_secs(5))
            .expect("the scrobble's request starts");

        // Quitting now, whether or not the bridge has heard of the failed
        // save yet, waits for Last.fm rather than approving the quit.
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(1)),
            &event_tx,
        );
        assert_eq!(state_saved(&event_rx), None, "the save waits for Last.fm");
        for event in lastfm_events.try_iter() {
            runtime.handle_wake(BridgeLoopWake::LastFm(event), &event_tx);
        }
        assert!(runtime.state.lastfm.unsaved_scrobbles);
        assert_eq!(runtime.state.lastfm.scrobbles_received, 1);
        assert_eq!(
            state_saved(&event_rx),
            None,
            "Last.fm waits for the network"
        );

        // The save does not wait for the network: past its deadline it
        // reports the loss, and the UI keeps the window open.
        runtime.expire_quit_save(Instant::now() + QUIT_SAVE_LASTFM_TIMEOUT, &event_tx);
        assert_eq!(
            state_saved(&event_rx),
            Some((
                1,
                Err(QuitSaveFailure::scrobbles(SaveProblem {
                    cause: SaveCause::Busy,
                    folder: None,
                    detail: String::new(),
                }))
            )),
            "the scrobbles, which Last.fm was too busy to save"
        );
        assert_eq!(
            test_log::lines_containing("not saved before quitting"),
            [
                "[ferrous] [lastfm] warning: 1 scrobble was not saved before quitting: \
              Last.fm is busy, possibly waiting for the network"
            ],
            "the log keeps how many"
        );

        // Last.fm's late answer settles nothing more.
        network.release.send(()).expect("release the request");
        let answer = lastfm_events
            .recv_timeout(Duration::from_secs(5))
            .expect("Last.fm answers");
        runtime.handle_wake(BridgeLoopWake::LastFm(answer), &event_tx);
        for event in lastfm_events.try_iter() {
            runtime.handle_wake(BridgeLoopWake::LastFm(event), &event_tx);
        }
        assert_eq!(state_saved(&event_rx), None);
        drop(network);
        let _ = lastfm.shutdown(Duration::from_secs(5));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn a_save_before_quitting_reports_scrobbles_that_lastfm_holds_only_in_memory() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        runtime.lastfm = lastfm;
        // The runtime's own Last.fm service is not heard from.
        runtime.lastfm_rx = never();
        let (event_tx, event_rx) = event_channel();
        let state_saved = |event_rx: &Receiver<BridgeEvent>| {
            event_rx.try_iter().find_map(|event| match event {
                BridgeEvent::StateSaved { request_id, result } => Some((request_id, result)),
                _ => None,
            })
        };

        // With nothing held only in memory, Last.fm is not asked.
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(1)),
            &event_tx,
        );
        assert_eq!(state_saved(&event_rx), Some((1, Ok(()))));
        assert!(commands.try_recv().is_err());

        // A scrobble Last.fm has not said it saved is not taken as saved:
        // the save waits for Last.fm, which handles the scrobble first.
        runtime
            .lastfm
            .command(LastFmCommand::QueueScrobble(crate::lastfm::ScrobbleEntry {
                account: String::new(),
                artist: "Artist".to_string(),
                track: "Track".to_string(),
                album: String::new(),
                track_number: None,
                duration_seconds: Some(200),
                timestamp_utc: 1_700_000_000,
            }));
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(10)),
            &event_tx,
        );
        assert!(matches!(
            commands.try_recv(),
            Ok(LastFmCommand::QueueScrobble(_))
        ));
        assert!(matches!(
            commands.try_recv(),
            Ok(LastFmCommand::SaveForQuit(10))
        ));
        assert_eq!(state_saved(&event_rx), None);
        // Once Last.fm says it received and saved it, and answers, the
        // save succeeds.
        let received = LastFmRuntimeState {
            scrobbles_received: 1,
            ..runtime.state.lastfm.clone()
        };
        runtime.handle_wake(
            BridgeLoopWake::LastFm(LastFmEvent::State(Box::new(received))),
            &event_tx,
        );
        runtime.handle_wake(
            BridgeLoopWake::LastFm(LastFmEvent::SavedForQuit {
                request_id: 10,
                result: Ok(()),
            }),
            &event_tx,
        );
        assert_eq!(state_saved(&event_rx), Some((10, Ok(()))));
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(11)),
            &event_tx,
        );
        assert_eq!(
            state_saved(&event_rx),
            Some((11, Ok(()))),
            "nothing is left unconfirmed"
        );

        runtime.state.lastfm.unsaved_scrobbles = true;
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(2)),
            &event_tx,
        );
        assert!(
            matches!(commands.try_recv(), Ok(LastFmCommand::SaveForQuit(2))),
            "Last.fm saves them first"
        );
        assert_eq!(state_saved(&event_rx), None, "the answer waits for Last.fm");
        let lost = SaveProblem::io(
            std::io::ErrorKind::StorageFull,
            "failed to save /data/lastfm_queue.json: No space left on device (os error 28)",
        );
        runtime.handle_wake(
            BridgeLoopWake::LastFm(LastFmEvent::SavedForQuit {
                request_id: 2,
                result: Err(lost.clone()),
            }),
            &event_tx,
        );
        assert_eq!(
            state_saved(&event_rx),
            Some((2, Err(QuitSaveFailure::scrobbles(lost))))
        );

        // A retry replaces the save it retries; Last.fm's answer to the
        // older one is not taken for it.
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(3)),
            &event_tx,
        );
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(4)),
            &event_tx,
        );
        for request_id in [3, 4] {
            runtime.handle_wake(
                BridgeLoopWake::LastFm(LastFmEvent::SavedForQuit {
                    request_id,
                    result: Ok(()),
                }),
                &event_tx,
            );
        }
        assert_eq!(state_saved(&event_rx), Some((4, Ok(()))));
        assert_eq!(state_saved(&event_rx), None);

        // A Last.fm service that stops answers the save that waits for it.
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(5)),
            &event_tx,
        );
        runtime.handle_wake(BridgeLoopWake::WorkerStopped(Worker::LastFm), &event_tx);
        assert!(matches!(
            state_saved(&event_rx),
            Some((5, Err(failure))) if failure.scrobbles
                && failure.detail().contains("Last.fm stopped unexpectedly")
        ));
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(6)),
            &event_tx,
        );
        assert_eq!(state_saved(&event_rx), Some((6, Ok(()))));
    }

    #[test]
    fn lastfm_problems_are_shown_once_each_as_lastfm_errors() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        let state = LastFmRuntimeState {
            status: crate::lastfm::Status::SessionExpired,
            problems: vec![
                crate::lastfm::Problem {
                    message: "Last.fm session expired.".to_string(),
                    warning: false,
                },
                crate::lastfm::Problem {
                    message: "Last.fm ignored 1 scrobble: Artist name missing".to_string(),
                    warning: true,
                },
            ],
            ..LastFmRuntimeState::default()
        };
        runtime.handle_wake(
            BridgeLoopWake::LastFm(LastFmEvent::State(Box::new(state))),
            &event_tx,
        );

        let errors: Vec<BridgeError> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error),
                _ => None,
            })
            .collect();
        assert_eq!(
            errors,
            [
                BridgeError::error(ErrorCategory::LastFm, "Last.fm session expired."),
                BridgeError::warning(
                    ErrorCategory::LastFm,
                    "Last.fm ignored 1 scrobble: Artist name missing"
                ),
            ]
        );
        // The bridge keeps the state without them, so they are not sent again.
        assert!(runtime.state.lastfm.problems.is_empty());
        assert_eq!(
            runtime.state.lastfm.status,
            crate::lastfm::Status::SessionExpired
        );
    }

    #[test]
    fn shutdown_reports_scrobbles_that_lastfm_could_not_save() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        runtime.lastfm = lastfm;
        let service = std::thread::spawn(move || {
            while let Ok(command) = commands.recv_timeout(Duration::from_secs(5)) {
                if let LastFmCommand::Shutdown(done) = command {
                    let _ = done.send(Err("Last.fm: 2 scrobbles were lost on quit.".to_string()));
                    break;
                }
            }
        });

        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        runtime.shutdown(&event_tx);
        service.join().expect("join Last.fm stand-in");

        assert!(matches!(
            event_rx.try_recv(),
            Ok(BridgeEvent::Error(error)) if error.message == "Last.fm: 2 scrobbles were lost on quit."
                && error.category == ErrorCategory::LastFm
        ));
        assert!(matches!(event_rx.try_recv(), Ok(BridgeEvent::Stopped)));
    }

    /// Tells the child process that
    /// `test_bridges_stop_in_time_while_gstreamer_rebuilds_its_registry`
    /// starts to run its part.
    #[cfg(feature = "gst")]
    const COLD_REGISTRY_CHILD_ENV: &str = "FERROUS_TEST_COLD_GSTREAMER_REGISTRY";

    /// With an empty cache directory, `GStreamer` rebuilds its plugin
    /// registry when it is first initialized (#241). A process initializes
    /// it only once, and another test may have done so already, so the
    /// bridge starts and stops in a child process with a cache directory of
    /// its own.
    #[cfg(feature = "gst")]
    #[test]
    fn test_bridges_stop_in_time_while_gstreamer_rebuilds_its_registry() {
        let cache = crate::paths::test_root().join("cold-gstreamer-cache");
        let _ = std::fs::remove_dir_all(&cache);
        std::fs::create_dir_all(&cache).expect("create the cache directory");

        let module = module_path!()
            .split_once("::")
            .map_or(module_path!(), |(_, module)| module);
        let name = format!("{module}::cold_gstreamer_registry_bridge");
        let mut child = std::process::Command::new(std::env::current_exe().expect("test binary"));
        child
            .args(["--exact", &name, "--ignored"])
            .env(COLD_REGISTRY_CHILD_ENV, "1")
            .env_remove("GST_REGISTRY")
            .env_remove("GST_REGISTRY_1_0")
            .env_remove("GST_REGISTRY_UPDATE");
        crate::paths::set_child_cache_home(&mut child, &cache);
        let output = child.output().expect("run the child process");
        let stdout = String::from_utf8_lossy(&output.stdout);
        assert!(
            output.status.success() && stdout.contains(&format!("test {name} ... ok")),
            "{stdout}{}",
            String::from_utf8_lossy(&output.stderr)
        );
        // The child rebuilt the registry in its own cache directory.
        assert!(cache.join("gstreamer-1.0").is_dir());
        std::fs::remove_dir_all(cache).expect("remove the cache directory");
    }

    /// The child process's part of
    /// `test_bridges_stop_in_time_while_gstreamer_rebuilds_its_registry`.
    #[cfg(feature = "gst")]
    #[test]
    #[ignore = "run in a child process by test_bridges_stop_in_time_while_gstreamer_rebuilds_its_registry"]
    fn cold_gstreamer_registry_bridge() {
        if std::env::var_os(COLD_REGISTRY_CHILD_ENV).is_none() {
            return;
        }
        assert!(
            !gstreamer::INITIALIZED.load(Ordering::SeqCst),
            "the bridge starts before GStreamer is initialized"
        );
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (event_tx, event_rx) = unbounded();

        assert!(
            runtime.shutdown(&event_tx),
            "{:?}",
            error_messages(&event_rx)
        );
    }

    #[test]
    fn renaming_the_playing_file_continues_its_lastfm_play() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, event_tx, _album) = queue_order_runtime();
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        runtime.lastfm = lastfm;
        let (old_path, new_path) = (p("/music/old name.flac"), p("/music/new name.flac"));
        runtime.state.queue = vec![old_path.clone()];
        runtime.state.lastfm.enabled = true;
        runtime.state.lastfm.build_configured = true;
        runtime.state.playback.current = Some(old_path.clone());
        runtime.state.playback.current_queue_index = Some(0);
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.state.playback.position_advancing = true;
        // A 600 s track qualifies after 240 s of listening.
        runtime.state.playback.duration = Duration::from_secs(600);
        runtime.state.metadata.source_path = Some(old_path.to_string_lossy().into_owned());
        runtime.state.metadata.artist = "Artist".to_string();
        runtime.state.metadata.title = "Track".to_string();
        runtime.state.last_track_change.path = Some(old_path.clone());
        let start = Instant::now();
        let tick = |runtime: &mut BridgeLoopRuntime, seconds| {
            events::tick_lastfm_playback_at(
                &runtime.state,
                &runtime.lastfm,
                &mut runtime.lastfm_tracker,
                start + Duration::from_secs(seconds),
                1_700_000_000 + i64::try_from(seconds).expect("seconds fit"),
            );
        };
        tick(&mut runtime, 0);

        runtime.apply_renamed_paths(
            1,
            Arc::new(PathRenames::from([(old_path, new_path.clone())])),
            imports::RenamedDetails::default(),
            crate::library::next_file_sequence(),
            &event_tx,
        );
        assert_eq!(runtime.state.playback.current.as_ref(), Some(&new_path));
        tick(&mut runtime, 120);
        tick(&mut runtime, 240);
        tick(&mut runtime, 300);

        let received = commands
            .try_iter()
            .map(|command| match command {
                LastFmCommand::SendNowPlaying(_) => "now playing".to_string(),
                LastFmCommand::QueueScrobble(entry) => format!("scrobble {}", entry.timestamp_utc),
                other => format!("{other:?}"),
            })
            .collect::<Vec<_>>();
        assert_eq!(received, vec!["now playing", "scrobble 1700000000"]);
    }

    /// A runtime whose playback commands the test receives instead of an
    /// engine, with an album "Artist - Album" of two tracks in its library.
    fn queue_order_runtime() -> (
        BridgeLoopRuntime,
        Receiver<PlaybackCommand>,
        Sender<BridgeEvent>,
        Vec<PathBuf>,
    ) {
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, _) = bounded::<BridgeEvent>(64);
        let (engine_tx, engine_rx) = unbounded();
        runtime.playback = PlaybackEngine::from_command_sender(engine_tx);
        let album = vec![p("/library/Album/1.flac"), p("/library/Album/2.flac")];
        let root = p("/library");
        runtime.state.library = Arc::new(LibrarySnapshot {
            tracks: album
                .iter()
                .map(|path| {
                    library_track(
                        &path.to_string_lossy(),
                        &root,
                        "Artist",
                        "Album",
                        None,
                        None,
                    )
                })
                .map(std::sync::Arc::new)
                .collect(),
            ..LibrarySnapshot::default()
        });
        (runtime, engine_rx, event_tx, album)
    }

    fn append_album() -> BridgeCommand {
        BridgeCommand::Library(BridgeLibraryCommand::AppendAlbumByKey {
            artist: "Artist".to_string(),
            album: "Album".to_string(),
        })
    }

    /// Reads the metadata events of `runtime`'s metadata worker into its
    /// state until one has a track total.
    fn apply_metadata_until_total(runtime: &mut BridgeLoopRuntime, total: u32) {
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            let event = runtime
                .metadata_rx
                .recv_deadline(deadline)
                .expect("metadata event");
            runtime.handle_metadata_event(event);
            if runtime.state.metadata.track_total == Some(total) {
                return;
            }
        }
    }

    /// A wave file numbered 2 of 8 in a directory of its own, and a runtime
    /// playing it.
    fn rescan_fixture(name: &str) -> (PathBuf, PathBuf, BridgeLoopRuntime, Sender<BridgeEvent>) {
        let dir = std::env::temp_dir().join(format!(
            "ferrous-rescan-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |elapsed| elapsed.as_nanos())
        ));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let track = dir.join("02.wav");
        crate::metadata::write_numbered_test_wave(&track, 2, 8);
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        // The tests set the playback state and send the library reports
        // themselves, and wait for the metadata worker's reads: a playback
        // snapshot naming no track would make the bridge forget the playing
        // file's read.
        cut_off_workers(&mut runtime, &[Worker::Metadata]);
        let (event_tx, _) = bounded::<BridgeEvent>(64);
        runtime.state.playback.current = Some(track.clone());
        (dir, track, runtime, event_tx)
    }

    /// Renumbers `track` 2 of 10, with a later time whatever the file
    /// system's clock resolution, and returns the scan's report of it.
    fn renumber_and_report(track: &Path) -> LibraryEvent {
        let read_at = std::fs::metadata(track)
            .and_then(|metadata| metadata.modified())
            .expect("fixture time");
        crate::metadata::write_numbered_test_wave(track, 2, 10);
        std::fs::File::options()
            .write(true)
            .open(track)
            .and_then(|file| file.set_modified(read_at + Duration::from_secs(1)))
            .expect("fixture time");
        let changed = crate::library::track_file_fingerprint(track).expect("changed file");
        let mut event = LibraryEvent::default();
        event.changes.changed_files = vec![(track.to_path_buf(), changed)];
        event
    }

    #[test]
    fn a_rescan_of_the_playing_file_changed_on_disk_reads_its_tags_again() {
        let _guard = test_guard();
        let (dir, track, mut runtime, event_tx) = rescan_fixture("shown");
        runtime.metadata.request(track.clone());
        apply_metadata_until_total(&mut runtime, 8);
        assert_eq!(runtime.state.metadata.shown_track_total(), Some(8));

        // Changed outside Ferrous, then found by a scan, whose row of the
        // file stays the same.
        let report = renumber_and_report(&track);
        let changed = report.changes.changed_files[0].1;
        assert_ne!(runtime.state.metadata.file_fingerprint, Some(changed));
        runtime.handle_wake(BridgeLoopWake::Library(report), &event_tx);
        apply_metadata_until_total(&mut runtime, 10);
        assert_eq!(runtime.state.metadata.shown_track_total(), Some(10));
        assert_eq!(runtime.state.metadata.file_fingerprint, Some(changed));

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_rescan_reported_before_older_metadata_arrives_reads_the_tags_again() {
        let _guard = test_guard();
        let (dir, track, mut runtime, _event_tx) = rescan_fixture("pending");
        // The track's first metadata is read before the change, but arrives
        // after the scan reported it.
        runtime.metadata.request(track.clone());
        let older = runtime
            .metadata_rx
            .recv_timeout(Duration::from_secs(10))
            .expect("metadata event");
        let MetadataEvent::Loaded(older_metadata) = &older else {
            panic!("a single request is never dropped: {older:?}");
        };
        assert_eq!(older_metadata.track_total, Some(8));
        // Handled one by one, so nothing else of the read arrives between.
        let report = renumber_and_report(&track);
        runtime.handle_library_events(Some(report));
        assert_eq!(runtime.state.metadata.track_total, None);
        runtime.handle_metadata_event(older);
        assert_eq!(runtime.state.metadata.shown_track_total(), Some(8));

        // It was read in an older state, so the tags are read again.
        apply_metadata_until_total(&mut runtime, 10);
        assert_eq!(runtime.state.metadata.shown_track_total(), Some(10));
        assert_eq!(
            runtime
                .state
                .playing_file_read
                .as_ref()
                .and_then(events::PlayingFileRead::reported),
            None
        );

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_rescan_read_dropped_for_a_request_for_another_file_is_read_again() {
        let _guard = test_guard();
        let (dir, track, mut runtime, event_tx) = rescan_fixture("dropped");
        // The track before, whose reads keep the metadata worker busy until
        // released.
        let previous = dir.join("01.wav");
        crate::metadata::write_numbered_test_wave(&previous, 1, 5);
        let (reading_tx, reading) = unbounded::<()>();
        let (release, release_rx) = bounded::<()>(1);
        let busy = previous.clone();
        (runtime.metadata, runtime.metadata_rx) =
            MetadataService::with_read_hook(move |path: &Path| {
                if path == busy {
                    let _ = reading_tx.send(());
                    let _ = release_rx.recv();
                }
            });
        runtime.metadata.request(track.clone());
        apply_metadata_until_total(&mut runtime, 8);
        runtime.metadata.request(previous.clone());
        reading
            .recv_timeout(Duration::from_secs(10))
            .expect("the worker reads the track before");

        // A scan reports the playing file changed, so its tags are asked for
        // again. A request for the track before comes after it, and the busy
        // worker reads only the newer request.
        let report = renumber_and_report(&track);
        let changed = report.changes.changed_files[0].1;
        runtime.handle_wake(BridgeLoopWake::Library(report), &event_tx);
        runtime.metadata.request(previous.clone());
        drop(release);

        apply_metadata_until_total(&mut runtime, 10);
        assert_eq!(runtime.state.metadata.shown_track_total(), Some(10));
        assert_eq!(runtime.state.metadata.file_fingerprint, Some(changed));
        assert_eq!(
            runtime.state.metadata.source_path.as_deref(),
            track.to_str()
        );
        assert_eq!(
            runtime
                .state
                .playing_file_read
                .as_ref()
                .and_then(events::PlayingFileRead::reported),
            None
        );

        let _ = std::fs::remove_dir_all(&dir);
    }

    /// Three wave files, the track before (1 of 5), the next track (2 of 8)
    /// and another file (3 of 3), and a runtime playing the track before,
    /// whose metadata worker records each read and stops at the first read
    /// of the other file until released.
    struct HeldMetadataFixture {
        dir: PathBuf,
        previous: PathBuf,
        next: PathBuf,
        other: PathBuf,
        runtime: BridgeLoopRuntime,
        event_tx: Sender<BridgeEvent>,
        reads: Arc<Mutex<Vec<PathBuf>>>,
        release: Sender<()>,
    }

    fn held_metadata_fixture(name: &str) -> HeldMetadataFixture {
        let (dir, _, mut runtime, event_tx) = rescan_fixture(name);
        let (previous, next, other) = (dir.join("01.wav"), dir.join("02.wav"), dir.join("03.wav"));
        crate::metadata::write_numbered_test_wave(&previous, 1, 5);
        crate::metadata::write_numbered_test_wave(&other, 3, 3);
        let reads = Arc::new(Mutex::new(Vec::new()));
        let (reading_tx, reading) = unbounded::<()>();
        let (release, release_rx) = bounded::<()>(1);
        let (busy, recorded) = (other.clone(), Arc::clone(&reads));
        (runtime.metadata, runtime.metadata_rx) =
            MetadataService::with_read_hook(move |path: &Path| {
                recorded.lock().expect("reads").push(path.to_path_buf());
                if path == busy {
                    let _ = reading_tx.send(());
                    let _ = release_rx.recv();
                }
            });
        runtime.state.playback.current = Some(previous.clone());
        runtime.state.playback.track_token = 1;
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.metadata.request(other.clone());
        reading
            .recv_timeout(Duration::from_secs(10))
            .expect("the worker reads the other file");
        HeldMetadataFixture {
            dir,
            previous,
            next,
            other,
            runtime,
            event_tx,
            reads,
            release,
        }
    }

    impl HeldMetadataFixture {
        fn change_track(&mut self, path: &Path, kind: TrackChangeKind) {
            self.runtime.handle_wake(
                BridgeLoopWake::Playback(PlaybackEvent::track_change(
                    path.to_path_buf(),
                    0,
                    kind,
                    2,
                    &self.runtime.state.playback,
                )),
                &self.event_tx,
            );
        }

        /// Releases the worker and applies its metadata until `path`'s,
        /// numbered of `total`, is shown, and returns the files it read.
        fn release_until_shown(self, path: &Path, total: u32) -> Vec<PathBuf> {
            let Self {
                dir,
                mut runtime,
                reads,
                release,
                ..
            } = self;
            drop(release);
            let deadline = Instant::now() + Duration::from_secs(10);
            while runtime.state.metadata.source_path.as_deref() != path.to_str()
                || runtime.state.metadata.track_total != Some(total)
            {
                let event = runtime
                    .metadata_rx
                    .recv_deadline(deadline)
                    .unwrap_or_else(|_| panic!("no metadata of {path:?} arrived"));
                runtime.handle_metadata_event(event);
            }
            let _ = std::fs::remove_dir_all(&dir);
            let reads = reads.lock().expect("reads").clone();
            reads
        }
    }

    #[test]
    fn a_track_changes_read_dropped_for_a_request_for_another_file_is_read_again() {
        let _guard = test_guard();
        // A manual change, a gapless one, and Repeat One.
        for (kind, to_next) in [
            (TrackChangeKind::Manual, true),
            (TrackChangeKind::Gapless, true),
            (TrackChangeKind::Gapless, false),
        ] {
            let mut fixture = held_metadata_fixture("change-dropped");
            let (path, total) = if to_next {
                (fixture.next.clone(), 8)
            } else {
                (fixture.previous.clone(), 5)
            };
            // The change asks for the track's metadata while the worker is
            // busy, and the playback snapshot still names the track before.
            // A late request for another file comes after it, and the worker
            // reads only the newer request.
            fixture.change_track(&path, kind.clone());
            fixture.runtime.metadata.request(fixture.other.clone());
            let reads = fixture.release_until_shown(&path, total);
            assert_eq!(reads.last(), Some(&path), "{kind:?}");
        }
    }

    #[test]
    fn artwork_applied_to_the_track_before_leaves_the_playing_tracks_read_alone() {
        let _guard = test_guard();
        let mut fixture = held_metadata_fixture("art-before");
        let (previous, next, other) = (
            fixture.previous.clone(),
            fixture.next.clone(),
            fixture.other.clone(),
        );
        fixture.change_track(&next, TrackChangeKind::Gapless);
        // The apply started while the track before played and finishes
        // before a playback snapshot names the next track.
        fixture.runtime.handle_wake(
            BridgeLoopWake::ApplyAlbumArt(ApplyAlbumArtEvent {
                track_path: previous.clone(),
                indexed_by_path: HashMap::from([(previous, indexed_titled("Before"))]),
                fingerprints: HashMap::new(),
                error: None,
            }),
            &fixture.event_tx,
        );
        let reads = fixture.release_until_shown(&next, 8);
        assert_eq!(reads, vec![other, next]);
    }

    #[test]
    fn a_tag_edit_refresh_before_the_snapshot_names_the_track_reads_the_playing_one() {
        let _guard = test_guard();
        let mut fixture = held_metadata_fixture("edit-window");
        let (previous, next, other) = (
            fixture.previous.clone(),
            fixture.next.clone(),
            fixture.other.clone(),
        );
        fixture.change_track(&next, TrackChangeKind::Manual);
        // The tag editor saved the album, both tracks among it, before a
        // playback snapshot names the next track.
        assert!(commands::apply_edited_details(
            &mut fixture.runtime.state,
            &HashMap::from([
                (previous.clone(), indexed_titled("Before")),
                (next.clone(), indexed_titled("Next")),
            ]),
            &HashMap::new(),
            &fixture.runtime.metadata,
        ));
        let reads = fixture.release_until_shown(&next, 8);
        assert_eq!(reads, vec![other, next]);
    }

    #[test]
    fn a_tag_edit_refresh_read_dropped_for_a_request_for_another_file_is_read_again() {
        let _guard = test_guard();
        let mut fixture = held_metadata_fixture("edit-dropped");
        let (previous, other) = (fixture.previous.clone(), fixture.other.clone());
        assert!(commands::apply_edited_details(
            &mut fixture.runtime.state,
            &HashMap::from([(previous.clone(), indexed_titled("Edited"))]),
            &HashMap::new(),
            &fixture.runtime.metadata,
        ));
        fixture.runtime.metadata.request(other.clone());
        let reads = fixture.release_until_shown(&previous, 5);
        assert_eq!(reads, vec![other.clone(), other, previous]);
    }

    /// A track file for imports, which expand and canonicalize their paths.
    fn import_fixture(name: &str) -> (PathBuf, PathBuf) {
        let dir =
            std::env::temp_dir().join(format!("ferrous-queue-order-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let track = dir.join("track.flac");
        std::fs::write(&track, b"stub").expect("fixture track");
        let track = std::fs::canonicalize(track).expect("canonical track");
        (dir, track)
    }

    #[test]
    fn quitting_after_export_finishes_the_playlist_before_the_bridge_stops() {
        let _guard = test_guard();
        let (dir, track) = import_fixture("export-on-quit");
        let path = dir.join("set.m3u8");
        let (tx, rx) = unbounded();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        runtime.state.queue = vec![track];
        runtime.handle_command(
            BridgeCommand::SaveQueueAsPlaylist {
                revision: runtime.state.queue_sync.revision(),
                path: path.clone(),
            },
            &tx,
        );
        // A refused request must leave the earlier export for shutdown to join.
        let (stale_tx, stale_rx) = unbounded();
        runtime.handle_command(
            BridgeCommand::SaveQueueAsPlaylist {
                revision: 0,
                path: path.clone(),
            },
            &stale_tx,
        );
        assert!(matches!(
            stale_rx.try_recv(),
            Ok(BridgeEvent::PlaylistSaved(Err(
                PlaylistSaveError::QueueChanged
            )))
        ));
        assert!(runtime.playlist_export.is_some());
        assert!(runtime.shutdown(&tx));
        let mut events = rx.try_iter();
        assert!(matches!(
            events.next(),
            Some(BridgeEvent::PlaylistSaved(Ok(())))
        ));
        assert!(matches!(events.next(), Some(BridgeEvent::Stopped)));
        assert!(path.is_file());
        std::fs::remove_dir_all(dir).unwrap();
    }

    fn apply_next_import_result(runtime: &mut BridgeLoopRuntime, event_tx: &Sender<BridgeEvent>) {
        let result = runtime
            .imports
            .results
            .recv_timeout(Duration::from_secs(5))
            .expect("import result");
        runtime.handle_wake(BridgeLoopWake::Import(result), event_tx);
    }

    fn wait_for_import_result(runtime: &BridgeLoopRuntime) {
        let deadline = Instant::now() + Duration::from_secs(5);
        while runtime.imports.results.is_empty() {
            assert!(Instant::now() < deadline, "import result");
            std::thread::sleep(Duration::from_millis(5));
        }
    }

    fn queue_ops(engine_rx: &Receiver<PlaybackCommand>) -> Vec<String> {
        engine_rx
            .try_iter()
            .map(|command| match command {
                PlaybackCommand::LoadQueue(tracks) => format!("load {tracks:?}"),
                PlaybackCommand::PlayQueue(tracks) => format!("play {tracks:?}"),
                PlaybackCommand::AddToQueue(tracks) => format!("add {tracks:?}"),
                PlaybackCommand::PlayAt(index) => format!("play at {index}"),
                PlaybackCommand::StartAt(index) => format!("start at {index}"),
                PlaybackCommand::JumpTo(index) => format!("jump to {index}"),
                PlaybackCommand::Play => "play".to_string(),
                other => format!("{other:?}"),
            })
            .collect()
    }

    #[test]
    fn play_track_then_append_album_keeps_both_in_order() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, album) = queue_order_runtime();
        let (dir, track) = import_fixture("play-then-append");

        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::PlayTrack(track.clone())),
            &event_tx,
        );
        runtime.handle_command(append_album(), &event_tx);
        assert!(
            runtime.state.queue.is_empty(),
            "the append waits for the track to import"
        );
        apply_next_import_result(&mut runtime, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        let expected = [vec![track.clone()], album.clone()].concat();
        assert_eq!(runtime.state.queue, expected);
        assert_eq!(runtime.state.selected_queue_index, Some(0));
        assert_eq!(
            queue_ops(&engine_rx),
            vec![format!("play {:?}", vec![track]), format!("add {album:?}"),]
        );
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn opening_thousands_of_files_queues_them_all_in_order_and_plays_the_first() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _) = queue_order_runtime();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-queue-order-open-many-{}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        // Reverse order, so a sort anywhere on the way would show.
        let tracks: Vec<PathBuf> = (0..5_000)
            .rev()
            .map(|i| {
                let track = dir.join(format!("{i:04} – Ärtist トラック.flac"));
                std::fs::write(&track, b"stub").expect("fixture track");
                std::fs::canonicalize(track).expect("canonical track")
            })
            .collect();

        // The command as the UI encodes it: a u16 id, a u32 payload length,
        // a u32 count, and u32-length strings.
        let mut payload = Vec::new();
        payload.extend_from_slice(&u32::try_from(tracks.len()).unwrap().to_le_bytes());
        for track in &tracks {
            ffi::push_string(&mut payload, &track.to_string_lossy());
        }
        assert!(payload.len() > usize::from(u16::MAX));
        let mut command = 15_u16.to_le_bytes().to_vec();
        command.extend_from_slice(&u32::try_from(payload.len()).unwrap().to_le_bytes());
        command.extend_from_slice(&payload);
        let parsed = ffi::parse_binary_command(&command)
            .expect("parse")
            .expect("command");

        runtime.handle_command(parsed, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        assert_eq!(runtime.state.queue, tracks);
        assert_eq!(runtime.state.selected_queue_index, Some(0));
        assert_eq!(
            queue_ops(&engine_rx),
            vec![format!("play {tracks:?}"),],
            "one queue change, playing from the first file"
        );
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn add_track_then_append_album_keeps_their_order() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, album) = queue_order_runtime();
        let (dir, track) = import_fixture("add-then-append");
        let existing = p("/library/existing.flac");
        runtime.state.queue = vec![existing.clone()];

        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AddTrack(track.clone())),
            &event_tx,
        );
        runtime.handle_command(append_album(), &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        assert_eq!(
            runtime.state.queue,
            [vec![existing, track.clone()], album.clone()].concat()
        );
        assert_eq!(
            queue_ops(&engine_rx),
            vec![format!("add {:?}", vec![track]), format!("add {album:?}")],
            "appends do not start playback"
        );
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn an_empty_library_replacement_preserves_earlier_and_later_appends() {
        let _guard = test_guard();
        let (mut runtime, engine, _, _) = queue_order_runtime();
        let (events, errors) = unbounded();
        let (dir, first) = import_fixture("empty-replacement");
        let last = p("/library/last.flac");
        runtime.imports.gate().rename(|| {
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::AddTrack(first.clone())),
                &events,
            );
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::ReplaceArtistByKey {
                    artist: "Missing".into(),
                }),
                &events,
            );
            runtime.handle_command(
                BridgeCommand::Queue(BridgeQueueCommand::Append(vec![last.clone()])),
                &events,
            );
            // The import waits for the rename. Its queue position matters,
            // but the stale selection can be reported immediately.
            apply_next_import_result(&mut runtime, &events);
            assert_eq!(error_messages(&errors), [commands::GONE_SELECTION_MESSAGE]);
            assert!(runtime.state.queue.is_empty());
            ((), PathRenames::default())
        });
        apply_next_import_result(&mut runtime, &events);
        assert_eq!(
            queued_tracks(&engine),
            [vec![first.clone()], vec![last.clone()]]
        );
        assert_eq!(runtime.state.queue, [first, last]);
        assert!(error_messages(&errors).is_empty());
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_library_replacement_follows_a_swap_once_and_keeps_the_next_append() {
        let _guard = test_guard();
        let (mut runtime, engine, events, _) = queue_order_runtime();
        let (dir, album) = play_next_library(&mut runtime, "queue-across-swap", 2);
        let last = p("/library/last.flac");
        // The rename is already in the channel, but the bridge is still
        // submitting paths from the library before the swap.
        runtime.imports.gate().rename(|| {
            let folder = album[0].parent().unwrap();
            (
                (),
                rename_files(folder, &[("01.flac", "02.flac"), ("02.flac", "01.flac")]),
            )
        });
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceAllTracks),
            &events,
        );
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Append(vec![last.clone()])),
            &events,
        );
        apply_next_import_result(&mut runtime, &events);
        apply_next_import_result(&mut runtime, &events);
        assert_eq!(
            runtime.state.queue,
            [album[1].clone(), album[0].clone(), last]
        );
        assert_eq!(queued_tracks(&engine), [vec![p("/library/last.flac")]]);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn indexed_play_replaces_a_selection_while_a_rename_blocks_the_file_reader() {
        let _guard = test_guard();
        let (mut runtime, engine, events, _) = queue_order_runtime();
        let (dir, album) = play_next_library(&mut runtime, "queue-past-import", 2);
        runtime.imports.gate().rename(|| {
            // The first selection needs a file read, which cannot start
            // under this rename. The second needs only the index.
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::QueueItems {
                    items: vec![LibraryQueueItem::Artist("Artist".into())],
                    placement: QueuePlacement::Replace,
                }),
                &events,
            );
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::ReplaceAllTracks),
                &events,
            );
            apply_next_import_result(&mut runtime, &events);
            assert_eq!(runtime.state.queue, album);
            assert_eq!(queue_ops(&engine), [format!("play {album:?}")]);
            ((), PathRenames::default())
        });
        // A subsequent file read is a barrier for the discarded job.
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AddTrack(album[0].clone())),
            &events,
        );
        apply_next_import_result(&mut runtime, &events);
        assert_eq!(
            runtime.state.queue,
            [album[0].clone(), album[1].clone(), album[0].clone()]
        );
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn replacement_discards_an_append_that_started_before_it() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, album) = queue_order_runtime();
        let (dir, track) = import_fixture("replace-after-append");

        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AppendAlbum(vec![track])),
            &event_tx,
        );
        wait_for_import_result(&runtime);
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceAlbumByKey {
                artist: "Artist".to_string(),
                album: "Album".to_string(),
            }),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        assert!(
            runtime.state.queue.is_empty(),
            "the earlier append waits for the replacement"
        );
        apply_next_import_result(&mut runtime, &event_tx);

        assert_eq!(runtime.state.queue, album, "the append was discarded");
        assert_eq!(queue_ops(&engine_rx), vec![format!("play {album:?}"),]);
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn clearing_the_queue_discards_a_pending_import() {
        let _guard = test_guard();
        let (dir, track) = import_fixture("clear-after-add");
        for command in [
            BridgeLibraryCommand::AddTrack(track),
            BridgeLibraryCommand::ReplaceAlbumByKey {
                artist: "Artist".into(),
                album: "Album".into(),
            },
        ] {
            let (mut runtime, _engine_rx, event_tx, _) = queue_order_runtime();
            runtime.handle_command(BridgeCommand::Library(command), &event_tx);
            let stale = runtime
                .imports
                .results
                .recv_timeout(Duration::from_secs(5))
                .expect("result ready before clear");
            runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
            let after = p("/library/after-clear.flac");
            runtime.handle_command(
                BridgeCommand::Queue(BridgeQueueCommand::Append(vec![after.clone()])),
                &event_tx,
            );
            runtime.handle_wake(BridgeLoopWake::Import(stale), &event_tx);
            assert_eq!(runtime.state.queue, [after]);
        }
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn redoing_a_clear_discards_a_pending_import() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, event_tx, _album) = queue_order_runtime();
        let (dir, track) = import_fixture("redo-clear-after-add");
        replace_queue(&mut runtime, &[p("/music/a.flac")], &event_tx);
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        let redo = runtime.state.snapshot(false).queue_undo.redo_id;

        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AddTrack(track)),
            &event_tx,
        );
        wait_for_import_result(&runtime);
        runtime.handle_command(ui_redo(redo), &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        assert!(runtime.state.queue.is_empty());
        let _ = std::fs::remove_dir_all(dir);
    }

    /// What the UI sends to remove the row at `index` of the queue it
    /// shows at `revision`.
    fn ui_remove(revision: u64, index: usize) -> BridgeCommand {
        BridgeCommand::QueueAt {
            revision,
            command: BridgeQueueCommand::Remove(index),
        }
    }

    #[test]
    fn a_removal_issued_before_an_import_replaced_the_queue_leaves_the_import_alone() {
        let _guard = test_guard();
        for removal_first in [false, true] {
            let (mut runtime, _engine_rx, event_tx, _album) = queue_order_runtime();
            let (dir, c) = import_fixture("stale-removal");
            let (a, b) = (p("/music/a.flac"), p("/music/b.flac"));
            runtime.handle_command(
                BridgeCommand::Queue(BridgeQueueCommand::Replace {
                    tracks: vec![a.clone(), b.clone()],
                    autoplay: false,
                }),
                &event_tx,
            );
            // The UI shows [a, b].
            let shown = runtime.state.queue_sync.revision();
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::PlayTrack(c.clone())),
                &event_tx,
            );
            wait_for_import_result(&runtime);
            // The loop takes the import's result and the user's removal of
            // a, sent while the UI showed [a, b], in either order.
            if removal_first {
                runtime.handle_command(ui_remove(shown, 0), &event_tx);
                apply_next_import_result(&mut runtime, &event_tx);
            } else {
                apply_next_import_result(&mut runtime, &event_tx);
                runtime.handle_command(ui_remove(shown, 0), &event_tx);
            }
            assert_eq!(
                runtime.state.queue,
                vec![c],
                "removal first: {removal_first}"
            );
            let _ = std::fs::remove_dir_all(dir);
        }
    }

    #[test]
    fn stale_queue_commands_act_on_the_rows_the_user_saw() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (event_tx_errors, event_rx) = bounded::<BridgeEvent>(64);
        let (a, b, c) = (p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac"));
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: vec![a.clone(), b.clone(), c.clone()],
                autoplay: false,
            }),
            &event_tx,
        );
        let shown = runtime.state.queue_sync.revision();
        // A row arrives at the top before the UI's commands do.
        runtime.state.queue.insert(0, p("/music/new.flac"));
        runtime.state.queue_sync.record(
            QueueEdit::Insert {
                at: 0,
                paths: vec![p("/music/new.flac")],
            },
            4,
        );
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_remove(shown, 1), &event_tx_errors);
        assert_eq!(runtime.state.queue, vec![p("/music/new.flac"), a, c]);
        assert_eq!(queue_ops(&engine_rx), vec!["RemoveAt(2)".to_string()]);
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::PlayAt(1),
            },
            &event_tx_errors,
        );
        assert!(queue_ops(&engine_rx).is_empty(), "b is gone; nothing plays");
        let errors: Vec<String> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error.message),
                _ => None,
            })
            .collect();
        assert_eq!(
            errors,
            ["The track you chose to play is no longer in the queue."]
        );
    }

    fn replace_queue(
        runtime: &mut BridgeLoopRuntime,
        tracks: &[PathBuf],
        event_tx: &Sender<BridgeEvent>,
    ) {
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: tracks.to_vec(),
                autoplay: false,
            }),
            event_tx,
        );
    }

    /// The undo of the change the bridge offers, as the UI sends it.
    fn ui_undo(id: u64) -> BridgeCommand {
        let mut command = 68_u16.to_le_bytes().to_vec();
        command.extend_from_slice(&8_u32.to_le_bytes());
        command.extend_from_slice(&id.to_le_bytes());
        ffi::parse_binary_command(&command)
            .expect("a valid command")
            .expect("a command")
    }

    /// The redo the bridge offers, as the UI sends it.
    fn ui_redo(id: u64) -> BridgeCommand {
        let mut command = 79_u16.to_le_bytes().to_vec();
        command.extend_from_slice(&8_u32.to_le_bytes());
        command.extend_from_slice(&id.to_le_bytes());
        ffi::parse_binary_command(&command)
            .expect("a valid command")
            .expect("a command")
    }

    fn restored_queues(engine_rx: &Receiver<PlaybackCommand>) -> Vec<(Vec<PathBuf>, usize)> {
        engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::RestoreQueue { paths, current, .. } => Some((paths, current)),
                _ => None,
            })
            .collect()
    }

    fn ui_select(revision: u64, serial: u64, selected: usize) -> BridgeCommand {
        BridgeCommand::SelectQueueAt {
            revision,
            serial,
            selected: Some(selected),
        }
    }

    /// The bridge with `queue` in it, sent to the UI.
    fn runtime_with_sent_queue(
        queue: &[PathBuf],
    ) -> (
        BridgeLoopRuntime,
        Sender<BridgeEvent>,
        Receiver<BridgeEvent>,
    ) {
        let (mut runtime, _engine_rx, _event_tx, _album) = queue_order_runtime();
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        replace_queue(&mut runtime, queue, &event_tx);
        assert!(runtime.emit_snapshot(&event_tx));
        (runtime, event_tx, event_rx)
    }

    /// A bridge with `count` queued rows sent to the UI, whose engine
    /// events the test sends on the returned sender.
    fn play_next_runtime(
        count: usize,
    ) -> (
        BridgeLoopRuntime,
        Receiver<PlaybackCommand>,
        Sender<PlaybackEvent>,
        Sender<BridgeEvent>,
        Vec<PathBuf>,
    ) {
        let (mut runtime, engine_rx, _, _) = queue_order_runtime();
        let (engine_events, playback_rx) = unbounded();
        runtime.playback_rx = playback_rx;
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(64);
        let queue: Vec<PathBuf> = (0..count)
            .map(|row| p(&format!("/music/{row}.flac")))
            .collect();
        replace_queue(&mut runtime, &queue, &event_tx);
        let _ = engine_rx.try_iter().count();
        (runtime, engine_rx, engine_events, event_tx, queue)
    }

    /// The engine's report of `rows` marked, made once it had applied
    /// `queue_commands` edits.
    fn marks_reported(rows: &[usize], queue_commands: u64) -> PlaybackEvent {
        PlaybackEvent::Snapshot(PlaybackSnapshot {
            play_next: rows.into(),
            queue_commands,
            ..PlaybackSnapshot::default()
        })
    }

    fn marks_shown(runtime: &BridgeLoopRuntime) -> Vec<usize> {
        runtime.state.snapshot(false).playback.play_next.to_vec()
    }

    fn mark_commands(engine_rx: &Receiver<PlaybackCommand>) -> Vec<String> {
        engine_rx
            .try_iter()
            .filter(|command| {
                matches!(
                    command,
                    PlaybackCommand::TogglePlayNext(_) | PlaybackCommand::SetPlayNext(_)
                )
            })
            .map(|command| format!("{command:?}"))
            .collect()
    }

    #[test]
    fn the_bridge_carries_the_engines_marks_across_its_edits_until_the_engine_reports() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, engine_events, event_tx, _) = play_next_runtime(5);
        let shown = runtime.state.queue_sync.revision();
        // Q on rows 4 and 2, at the revision the UI shows; the engine owns
        // the marks, so the bridge shows them once the engine reports.
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::TogglePlayNext(vec![4, 2]),
            },
            &event_tx,
        );
        assert_eq!(mark_commands(&engine_rx), ["TogglePlayNext([4, 2])"]);
        assert!(marks_shown(&runtime).is_empty());
        let sent = runtime.playback.queue_commands_sent();
        engine_events.send(marks_reported(&[2, 4], sent)).unwrap();
        assert_eq!(
            runtime.pump_bridge_events(&event_tx),
            SnapshotUrgency::Immediate
        );
        assert_eq!(marks_shown(&runtime), [2, 4]);

        // A removal carries them with their rows, and is offered for undo.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::RemoveMany(vec![0])),
            &event_tx,
        );
        assert_eq!(marks_shown(&runtime), [1, 3]);
        let offer = runtime.state.queue_undo.state().offer_id;
        assert_ne!(offer, 0);
        // A report from before the engine applied the removal is stale.
        engine_events.send(marks_reported(&[2, 4], sent)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(marks_shown(&runtime), [1, 3]);

        // Marking is no change to undo, and keeps the undo offered.
        let edited = runtime.state.queue_sync.revision();
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: edited,
                command: BridgeQueueCommand::TogglePlayNext(vec![1]),
            },
            &event_tx,
        );
        assert_eq!(runtime.state.queue_undo.state().offer_id, offer);
        engine_events
            .send(marks_reported(&[3], runtime.playback.queue_commands_sent()))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(marks_shown(&runtime), [3]);

        // A command for the rows the UI showed before the removal reaches
        // the rows it named; a removed one is left out.
        let _ = mark_commands(&engine_rx);
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::TogglePlayNext(vec![0, 4]),
            },
            &event_tx,
        );
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::ClearPlayNext),
            &event_tx,
        );
        assert_eq!(
            mark_commands(&engine_rx),
            ["TogglePlayNext([3])", "SetPlayNext([])"]
        );
        assert_eq!(runtime.state.queue_undo.state().offer_id, offer);

        // A stale report that wakes the bridge on its own is refused too.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Remove(0)),
            &event_tx,
        );
        assert_eq!(marks_shown(&runtime), [2]);
        let stale = marks_reported(&[0, 1], runtime.playback.queue_commands_sent() - 1);
        runtime.handle_wake(BridgeLoopWake::Playback(stale), &event_tx);
        assert_eq!(marks_shown(&runtime), [2]);
        // The engine's report once it applied them shows at once, though
        // its marks are those of the stale one.
        let current = marks_reported(&[0, 1], runtime.playback.queue_commands_sent());
        engine_events.send(current).unwrap();
        assert_eq!(
            runtime.pump_bridge_events(&event_tx),
            SnapshotUrgency::Immediate
        );
        assert_eq!(marks_shown(&runtime), [0, 1]);
    }

    #[test]
    fn undoing_a_removal_or_a_replacement_brings_back_the_marks_of_its_rows() {
        use crate::playback::PlayNextRestore;

        let _guard = test_guard();
        let (mut runtime, engine_rx, engine_events, event_tx, queue) = play_next_runtime(5);
        engine_events
            .send(marks_reported(
                &[3, 1],
                runtime.playback.queue_commands_sent(),
            ))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::RemoveMany(vec![1, 2])),
            &event_tx,
        );
        assert_eq!(marks_shown(&runtime), [1]);
        let restores = |engine_rx: &Receiver<PlaybackCommand>| -> Vec<PlayNextRestore> {
            engine_rx
                .try_iter()
                .filter_map(|command| match command {
                    PlaybackCommand::RestoreQueue { play_next, .. } => Some(play_next),
                    _ => None,
                })
                .collect()
        };
        let _ = restores(&engine_rx);
        let offer = runtime.state.queue_undo.state().offer_id;
        runtime.handle_command(ui_undo(offer), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(
            restores(&engine_rx),
            [PlayNextRestore::Reinserted {
                rows: vec![1, 2],
                before: vec![3, 1],
            }]
        );
        // The bridge shows what the engine makes of them.
        assert_eq!(marks_shown(&runtime), [3, 1]);

        // A replaced queue comes back with its marks; a redo brings back
        // the replacement with its own, none here.
        let other = vec![p("/music/other.flac")];
        replace_queue(&mut runtime, &other, &event_tx);
        assert!(marks_shown(&runtime).is_empty());
        let offer = runtime.state.queue_undo.state().offer_id;
        runtime.handle_command(ui_undo(offer), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(restores(&engine_rx), [PlayNextRestore::Rows(vec![3, 1])]);
        assert_eq!(marks_shown(&runtime), [3, 1]);
        let redo = runtime.state.queue_undo.state().redo_id;
        runtime.handle_command(ui_redo(redo), &event_tx);
        assert_eq!(runtime.state.queue, other);
        assert_eq!(restores(&engine_rx), [PlayNextRestore::Rows(Vec::new())]);
        assert!(marks_shown(&runtime).is_empty());
        // Its undo brings the marks back once more.
        let offer = runtime.state.queue_undo.state().offer_id;
        runtime.handle_command(ui_undo(offer), &event_tx);
        assert_eq!(restores(&engine_rx), [PlayNextRestore::Rows(vec![3, 1])]);
    }

    #[test]
    fn the_next_snapshot_answers_every_selection_command() {
        let _guard = test_guard();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac")];
        let (mut runtime, event_tx, _event_rx) = runtime_with_sent_queue(&queue);
        let shown = runtime.state.queue_sync.revision();
        let no_edits = |base_revision| {
            Some(QueueUpdate::Edits {
                base_revision,
                edits: Vec::new(),
            })
        };

        // A row is selected.
        assert_eq!(
            runtime.handle_command(ui_select(shown, 1, 1), &event_tx),
            SnapshotUrgency::Immediate
        );
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.queue_update, no_edits(shown));
        assert_eq!(snapshot.selected_queue_index, Some(1));
        assert_eq!(snapshot.queue_selection_serial, 1);
        assert!(runtime.emit_snapshot(&event_tx));
        assert_eq!(runtime.state.snapshot(false).queue_update, None);

        // The selected row is selected again, which changes nothing.
        assert_eq!(
            runtime.handle_command(ui_select(shown, 2, 1), &event_tx),
            SnapshotUrgency::Immediate
        );
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.queue_update, no_edits(shown));
        assert_eq!(snapshot.queue_selection_serial, 2);
        assert!(runtime.emit_snapshot(&event_tx));

        // The row the command names is gone, so the command is dropped.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Remove(2)),
            &event_tx,
        );
        assert!(runtime.emit_snapshot(&event_tx));
        let edited = runtime.state.queue_sync.revision();
        assert_eq!(
            runtime.handle_command(ui_select(shown, 3, 2), &event_tx),
            SnapshotUrgency::Immediate
        );
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.queue_update, no_edits(edited));
        assert_eq!(snapshot.selected_queue_index, Some(1));
        assert_eq!(snapshot.queue_selection_serial, 3);
        assert!(runtime.emit_snapshot(&event_tx));

        // A revision the bridge never had drops the command too.
        assert_eq!(
            runtime.handle_command(ui_select(edited + 1, 4, 0), &event_tx),
            SnapshotUrgency::Immediate
        );
        assert_eq!(runtime.state.snapshot(false).queue_selection_serial, 4);
    }

    #[test]
    fn a_selection_and_a_move_report_where_the_row_went() {
        let _guard = test_guard();
        let queue = vec![
            p("/music/a.flac"),
            p("/music/b.flac"),
            p("/music/c.flac"),
            p("/music/d.flac"),
        ];
        let (mut runtime, event_tx, _event_rx) = runtime_with_sent_queue(&queue);
        let shown = runtime.state.queue_sync.revision();

        runtime.handle_command(ui_select(shown, 1, 1), &event_tx);
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::Move { from: 1, to: 3 },
            },
            &event_tx,
        );

        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.selected_queue_index, Some(3));
        assert_eq!(snapshot.queue_selection_serial, 1);
        assert_eq!(
            snapshot.queue_update,
            Some(QueueUpdate::Edits {
                base_revision: shown,
                edits: vec![QueueEdit::Move { from: 1, to: 3 }],
            })
        );
    }

    #[test]
    fn the_row_playing_selected_reaches_the_ui_without_a_queue_change() {
        let _guard = test_guard();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        let (mut runtime, event_tx, _event_rx) = runtime_with_sent_queue(&queue);
        let shown = runtime.state.queue_sync.revision();

        let urgency = runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::PlayAt(1),
            },
            &event_tx,
        );

        assert_eq!(urgency, SnapshotUrgency::Immediate);
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.selected_queue_index, Some(1));
        assert_eq!(
            snapshot.queue_update,
            Some(QueueUpdate::Edits {
                base_revision: shown,
                edits: Vec::new(),
            })
        );
    }

    #[test]
    fn an_undo_brings_back_a_cleared_queue_with_its_selection_and_current_track() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        // Replacing the empty queue is a step of its own.
        let replaced = runtime.state.snapshot(false).queue_undo;
        assert_eq!(replaced.kind, Some(QueueUndoKind::Replaced));
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(1))),
            &event_tx,
        );
        runtime.state.playback.current_queue_index = Some(2);
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_ne!(offer.offer_id, 0);
        assert_eq!(offer.kind, Some(QueueUndoKind::Cleared));
        // Clearing the empty queue again keeps what the first clear took.
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        assert_eq!(runtime.state.snapshot(false).queue_undo, offer);
        // Clearing stopped playback.
        runtime.state.playback.current_queue_index = None;
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(1));
        // The engine gets the queue with the track that was current.
        assert_eq!(restored_queues(&engine_rx), vec![(queue.clone(), 2)]);
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(snapshot.queue_update, Some(QueueUpdate::Full(queue)));
        // An undo applies once, and the replacement is next.
        assert_eq!(snapshot.queue_undo.offer_id, replaced.offer_id);
        let restored = snapshot.queue_undo.restored.expect("the restored rows");
        assert_eq!(restored.id, offer.offer_id);
        assert_eq!(restored.revision, snapshot.queue_revision);
        assert_eq!(restored.ranges, vec![(1, 1)]);
    }

    #[test]
    fn an_undo_of_a_clear_while_stopped_brings_back_the_stopped_track_not_the_selection() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        // B played and was stopped: the engine keeps B but reports no row,
        // as the GStreamer backend does. Then C is selected, not played.
        runtime.state.playback.state = PlaybackState::Stopped;
        runtime.state.playback.current = Some(queue[1].clone());
        runtime.state.playback.current_queue_index = None;
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(2))),
            &event_tx,
        );
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let offer = runtime.state.snapshot(false).queue_undo.offer_id;
        // Clearing leaves the engine with no track.
        runtime.state.playback.current = None;
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(offer), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(2));
        // B comes back as the current track, so Play starts B.
        assert_eq!(restored_queues(&engine_rx), vec![(queue, 1)]);
    }

    #[test]
    fn an_undo_of_a_clear_while_stopped_brings_back_the_stopped_row_of_a_repeated_track() {
        let _guard = test_guard();
        for remove_first_row in [false, true] {
            let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
            let (a, b, c) = (p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac"));
            let queue = vec![a.clone(), b, a.clone(), c];
            replace_queue(&mut runtime, &queue, &event_tx);
            let loaded = runtime.playback.queue_commands_sent();
            let engine = |state, row: Option<usize>| {
                BridgeLoopWake::Playback(PlaybackEvent::Snapshot(PlaybackSnapshot {
                    state,
                    current: Some(a.clone()),
                    current_queue_index: row,
                    queue_commands: loaded,
                    ..PlaybackSnapshot::default()
                }))
            };
            // The second A plays, then stops: the engine keeps A but reports
            // no row, as the GStreamer backend does.
            runtime.handle_wake(engine(PlaybackState::Playing, Some(2)), &event_tx);
            runtime.handle_wake(engine(PlaybackState::Stopped, None), &event_tx);
            let mut expected = queue.clone();
            let mut stopped_row = 2;
            if remove_first_row {
                // A row removed while stopped moves the stopped track up.
                let shown = runtime.state.queue_sync.revision();
                runtime.handle_command(ui_remove(shown, 0), &event_tx);
                expected.remove(0);
                stopped_row = 1;
            }
            runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
            let offer = runtime.state.snapshot(false).queue_undo.offer_id;
            runtime.handle_wake(
                BridgeLoopWake::Playback(PlaybackEvent::Snapshot(PlaybackSnapshot::default())),
                &event_tx,
            );
            let _ = queue_ops(&engine_rx);

            runtime.handle_command(ui_undo(offer), &event_tx);
            assert_eq!(runtime.state.queue, expected);
            assert_eq!(
                restored_queues(&engine_rx),
                vec![(expected, stopped_row)],
                "the row of the A that stopped; removed first: {remove_first_row}"
            );
        }
    }

    #[test]
    fn an_undo_puts_removed_rows_back_where_they_were_around_the_playing_track() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, _event_tx, _album) = queue_order_runtime();
        // Snapshots reach the UI, so edits travel as edits.
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(64);
        let queue: Vec<PathBuf> = ["a", "b", "c", "d", "e"]
            .iter()
            .map(|name| p(&format!("/music/{name}.flac")))
            .collect();
        replace_queue(&mut runtime, &queue, &event_tx);
        assert!(runtime.emit_snapshot(&event_tx));
        let shown = runtime.state.queue_sync.revision();
        runtime.handle_command(
            BridgeCommand::QueueAt {
                revision: shown,
                command: BridgeQueueCommand::RemoveMany(vec![3, 0, 1]),
            },
            &event_tx,
        );
        assert_eq!(
            runtime.state.queue,
            vec![queue[2].clone(), queue[4].clone()]
        );
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Removed));
        // e, now row 1, plays.
        runtime.state.playback.current_queue_index = Some(1);
        assert!(runtime.emit_snapshot(&event_tx));
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(restored_queues(&engine_rx), vec![(queue.clone(), 4)]);
        // The rows come back as edits, so the UI keeps its scroll position.
        let snapshot = runtime.state.snapshot(false);
        assert_eq!(
            snapshot.queue_update,
            Some(QueueUpdate::Edits {
                base_revision: snapshot.queue_revision - 2,
                edits: vec![
                    QueueEdit::Insert {
                        at: 0,
                        paths: queue[..2].to_vec()
                    },
                    QueueEdit::Insert {
                        at: 3,
                        paths: vec![queue[3].clone()]
                    },
                ],
            })
        );
        assert_eq!(
            snapshot.queue_undo.restored.expect("restored").ranges,
            vec![(0, 2), (3, 1)]
        );
        // A command the UI sent before the undo still finds its row.
        runtime.handle_command(ui_remove(shown + 1, 1), &event_tx);
        assert_eq!(runtime.state.queue.last(), Some(&queue[3]));
    }

    #[test]
    fn an_undo_of_a_replacement_brings_back_the_queue_it_replaced() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        runtime.state.playback.current_queue_index = Some(1);
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceAlbumByKey {
                artist: "Artist".to_string(),
                album: "Album".to_string(),
            }),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        assert_eq!(runtime.state.queue, album);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Replaced));
        // The album plays from its first track.
        runtime.state.playback.current_queue_index = Some(0);
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        // The engine's row is in the album, not in the restored queue, so
        // the hint is the row that was current before; the engine stops
        // there since the album track it plays is not in that queue.
        assert_eq!(restored_queues(&engine_rx), vec![(queue, 1)]);
    }

    /// A move of `rows` as the UI sends it: `how` 0 before row `at`, 1 up,
    /// 2 down.
    fn ui_move_rows(revision: u64, how: u8, at: u32, rows: &[u32]) -> BridgeCommand {
        let mut payload = revision.to_le_bytes().to_vec();
        payload.push(how);
        payload.extend_from_slice(&at.to_le_bytes());
        payload.extend_from_slice(&u32::try_from(rows.len()).expect("count").to_le_bytes());
        for row in rows {
            payload.extend_from_slice(&row.to_le_bytes());
        }
        let mut command = 70_u16.to_le_bytes().to_vec();
        command.extend_from_slice(&u32::try_from(payload.len()).expect("len").to_le_bytes());
        command.extend_from_slice(&payload);
        ffi::parse_binary_command(&command)
            .expect("a valid command")
            .expect("a command")
    }

    fn reorders(engine_rx: &Receiver<PlaybackCommand>) -> Vec<Vec<usize>> {
        engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::ReorderQueue(order) => Some(order),
                _ => None,
            })
            .collect()
    }

    /// Until the engine reports where its track went, the snapshot sent
    /// with a queue edit keeps the playing row on the row it was: moved
    /// with it, or none when the edit took it out.
    #[test]
    fn a_queue_edit_takes_the_playing_row_with_it() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, event_tx, _album) = queue_order_runtime();
        let (a, b, c, d) = (
            p("/music/a.flac"),
            p("/music/b.flac"),
            p("/music/c.flac"),
            p("/music/d.flac"),
        );
        let playing_row = |runtime: &BridgeLoopRuntime| {
            runtime.state.snapshot(false).playback.current_queue_index
        };
        replace_queue(&mut runtime, &[a, b, c.clone(), d.clone()], &event_tx);
        runtime.state.playback.current = Some(c.clone());
        runtime.state.playback.current_queue_index = Some(2);

        let edits = [
            (BridgeQueueCommand::Remove(0), Some(1), "a row before it"),
            (
                BridgeQueueCommand::RemoveMany(vec![2]),
                Some(1),
                "a row after it",
            ),
            (
                BridgeQueueCommand::Move { from: 1, to: 0 },
                Some(0),
                "its own row moved",
            ),
            (
                BridgeQueueCommand::Move { from: 1, to: 0 },
                Some(1),
                "a row moved past it",
            ),
            (BridgeQueueCommand::Remove(1), None, "its own row"),
        ];
        for (edit, row, case) in edits {
            runtime.handle_command(BridgeCommand::Queue(edit), &event_tx);
            assert_eq!(playing_row(&runtime), row, "{case}");
            if let Some(row) = row {
                assert_eq!(runtime.state.queue.get(row), Some(&c), "{case}");
            }
        }

        replace_queue(&mut runtime, &[c.clone(), d.clone()], &event_tx);
        runtime.state.playback.current_queue_index = Some(0);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: vec![d, c],
                autoplay: true,
            }),
            &event_tx,
        );
        assert_eq!(playing_row(&runtime), None, "a replaced queue");
    }

    #[test]
    fn moving_rows_moves_them_all_one_undo_puts_them_back_and_a_redo_moves_them_again() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, _event_tx, _album) = queue_order_runtime();
        // Snapshots reach the UI, so edits travel as edits.
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(64);
        let (a, b, c, d, e) = (
            p("/music/a.flac"),
            p("/music/b.flac"),
            p("/music/c.flac"),
            p("/music/d.flac"),
            p("/music/e.flac"),
        );
        // A is queued twice; the second A plays.
        let queue = vec![
            a.clone(),
            b.clone(),
            a.clone(),
            c.clone(),
            d.clone(),
            e.clone(),
        ];
        replace_queue(&mut runtime, &queue, &event_tx);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(3))),
            &event_tx,
        );
        runtime.state.playback.current = Some(a.clone());
        runtime.state.playback.current_queue_index = Some(2);
        assert!(runtime.emit_snapshot(&event_tx));
        let mut ui = runtime.state.queue.clone();
        let shown = runtime.state.queue_sync.revision();
        let _ = queue_ops(&engine_rx);

        // The first A and C, not next to each other, are dropped before E.
        runtime.handle_command(ui_move_rows(shown, 0, 5, &[3, 0]), &event_tx);
        let moved = vec![
            b.clone(),
            a.clone(),
            d.clone(),
            a.clone(),
            c.clone(),
            e.clone(),
        ];
        assert_eq!(runtime.state.queue, moved);
        // The engine reorders its rows in one step, keeping the playing A,
        // which is row 1 now, not the moved A at row 3.
        assert_eq!(reorders(&engine_rx), vec![vec![1, 2, 4, 0, 3, 5]]);
        assert_eq!(runtime.state.playback.current_queue_index, Some(1));
        assert_eq!(runtime.state.selected_queue_index, Some(4));
        // The UI gets row moves, so it keeps its rows and selection.
        let snapshot = runtime.state.snapshot(false);
        let Some(QueueUpdate::Edits { edits, .. }) = &snapshot.queue_update else {
            panic!("row moves, got {:?}", snapshot.queue_update);
        };
        assert!(edits.len() <= 2, "{edits:?}");
        for edit in edits {
            assert!(edit.apply_to(&mut ui));
        }
        assert_eq!(ui, moved);
        let offer = snapshot.queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Moved));
        // B, which did not move, is selected; the undo brings back the
        // selection from before the move.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(0))),
            &event_tx,
        );
        assert!(runtime.emit_snapshot(&event_tx));

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(reorders(&engine_rx), vec![vec![3, 0, 1, 4, 2, 5]]);
        assert_eq!(runtime.state.playback.current_queue_index, Some(2));
        assert_eq!(runtime.state.selected_queue_index, Some(3));
        let snapshot = runtime.state.snapshot(false);
        let Some(QueueUpdate::Edits { edits, .. }) = &snapshot.queue_update else {
            panic!("row moves, got {:?}", snapshot.queue_update);
        };
        for edit in edits {
            assert!(edit.apply_to(&mut ui));
        }
        assert_eq!(ui, queue);
        // An undo applies once; the replacement that filled the queue is
        // next.
        assert_ne!(snapshot.queue_undo.offer_id, offer.offer_id);
        assert_eq!(snapshot.queue_undo.kind, Some(QueueUndoKind::Replaced));
        // The moved rows are selected again.
        assert_eq!(
            snapshot.queue_undo.restored.expect("restored").ranges,
            vec![(0, 1), (3, 1)]
        );
        let redo = snapshot.queue_undo.redo_id;
        assert_eq!(snapshot.queue_undo.redo_kind, Some(QueueUndoKind::Moved));
        assert!(runtime.emit_snapshot(&event_tx));

        // A redo moves them again, in one step, and selects them where they
        // went; the selected row, C, goes along.
        runtime.handle_command(ui_redo(redo), &event_tx);
        assert_eq!(runtime.state.queue, moved);
        assert_eq!(reorders(&engine_rx), vec![vec![1, 2, 4, 0, 3, 5]]);
        assert_eq!(runtime.state.playback.current_queue_index, Some(1));
        assert_eq!(runtime.state.selected_queue_index, Some(4));
        let snapshot = runtime.state.snapshot(false);
        let Some(QueueUpdate::Edits { edits, .. }) = &snapshot.queue_update else {
            panic!("row moves, got {:?}", snapshot.queue_update);
        };
        for edit in edits {
            assert!(edit.apply_to(&mut ui));
        }
        assert_eq!(ui, moved);
        assert_eq!(snapshot.queue_undo.redo_id, 0, "a redo applies once");
        assert_eq!(snapshot.queue_undo.kind, Some(QueueUndoKind::Moved));
        let restored = snapshot.queue_undo.restored.expect("the moved rows");
        assert_eq!((restored.id, restored.ranges), (redo, vec![(3, 2)]));
        assert!(runtime.emit_snapshot(&event_tx));

        // And it can be undone again.
        runtime.handle_command(ui_undo(snapshot.queue_undo.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(3));
    }

    #[test]
    fn rows_moved_up_down_or_from_an_older_queue_land_where_the_user_saw_them() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let tracks: Vec<PathBuf> = ["a", "b", "c", "d", "e"]
            .iter()
            .map(|name| p(&format!("/music/{name}.flac")))
            .collect();
        replace_queue(&mut runtime, &tracks, &event_tx);
        let shown = runtime.state.queue_sync.revision();
        // B and D move up a row each.
        runtime.handle_command(ui_move_rows(shown, 1, 0, &[1, 3]), &event_tx);
        let names = |queue: &[PathBuf]| {
            queue
                .iter()
                .map(|path| {
                    path.file_stem()
                        .expect("stem")
                        .to_string_lossy()
                        .into_owned()
                })
                .collect::<String>()
        };
        assert_eq!(names(&runtime.state.queue), "badce");
        // B and D move down again.
        runtime.handle_command(
            ui_move_rows(runtime.state.queue_sync.revision(), 2, 0, &[0, 2]),
            &event_tx,
        );
        assert_eq!(names(&runtime.state.queue), "abcde");
        // A row arrives at the top before a drag the UI started on "abcde":
        // C goes before E all the same.
        let shown = runtime.state.queue_sync.revision();
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::InsertAt {
                revision: shown,
                at: 0,
                tracks: vec![p("/music/x.flac")],
            }),
            &event_tx,
        );
        assert_eq!(names(&runtime.state.queue), "xabcde");
        runtime.handle_command(ui_move_rows(shown, 0, 4, &[2]), &event_tx);
        assert_eq!(names(&runtime.state.queue), "xabdce");
        let ops = queue_ops(&engine_rx);
        assert!(
            ops.iter()
                .any(|op| op.starts_with("InsertIntoQueue { at: 0")),
            "{ops:?}"
        );
    }

    #[test]
    fn a_library_selection_replaces_the_queue_as_one_change_to_undo() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (dir, _) = import_fixture("library-selection");
        let root = std::fs::canonicalize(&dir).expect("root");
        let track_path = |relative: &str| {
            let path = root.join(relative);
            std::fs::create_dir_all(path.parent().expect("parent")).expect("dirs");
            std::fs::write(&path, b"stub").expect("track");
            path
        };
        let first = track_path("Artist/Album/01.flac");
        let second = track_path("Artist/Album/02.flac");
        let other = track_path("Other/Album/01.flac");
        runtime.state.library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: [&first, &second, &other]
                .iter()
                .enumerate()
                .map(|(index, path)| {
                    let artist = if index == 2 { "Other" } else { "Artist" };
                    Arc::new(library_track(
                        &path.to_string_lossy(),
                        &root,
                        artist,
                        "Album",
                        None,
                        u32::try_from(index + 1).ok(),
                    ))
                })
                .collect(),
            ..LibrarySnapshot::default()
        });
        let queue = vec![p("/music/a.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        let _ = queue_ops(&engine_rx);

        // A track row and an artist row, played together.
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::QueueItems {
                items: vec![
                    LibraryQueueItem::Paths(vec![other.clone()]),
                    LibraryQueueItem::Artist("Artist".to_string()),
                ],
                placement: QueuePlacement::Replace,
            }),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        let selection = vec![other.clone(), first.clone(), second.clone()];
        assert_eq!(runtime.state.queue, selection);
        assert_eq!(queue_ops(&engine_rx), vec![format!("play {selection:?}"),]);
        // One undo brings back the queue the selection replaced.
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Replaced));
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);

        // Rows dropped onto the queue go where they were dropped.
        let shown = runtime.state.queue_sync.revision();
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::QueueItems {
                items: vec![LibraryQueueItem::Paths(vec![first.clone()])],
                placement: QueuePlacement::Insert {
                    revision: shown,
                    at: 0,
                },
            }),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        assert_eq!(runtime.state.queue, vec![first.clone(), queue[0].clone()]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A library under a temporary root with Artist's Album of `tracks`
    /// files, which the import worker reads; returns the root and the
    /// album's files.
    fn play_next_library(
        runtime: &mut BridgeLoopRuntime,
        name: &str,
        tracks: usize,
    ) -> (PathBuf, Vec<PathBuf>) {
        let (dir, _) = import_fixture(name);
        let root = std::fs::canonicalize(&dir).expect("root");
        let album: Vec<PathBuf> = (1..=tracks)
            .map(|track| {
                let path = root.join(format!("Artist/Album/{track:02}.flac"));
                std::fs::create_dir_all(path.parent().expect("parent")).expect("dirs");
                std::fs::write(&path, b"stub").expect("track");
                path
            })
            .collect();
        runtime.state.library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: album
                .iter()
                .enumerate()
                .map(|(index, path)| {
                    Arc::new(library_track(
                        &path.to_string_lossy(),
                        &root,
                        "Artist",
                        "Album",
                        None,
                        u32::try_from(index + 1).ok(),
                    ))
                })
                .collect(),
            ..LibrarySnapshot::default()
        });
        (dir, album)
    }

    #[test]
    fn queueing_library_rows_and_pausing_do_not_wait_for_cover_discovery() {
        let _guard = test_guard();
        let (mut runtime, engine, events, _) = queue_order_runtime();
        let (dir, album) = play_next_library(&mut runtime, "queue-without-covers", 2);
        let library = Arc::clone(&runtime.state.library);
        let root = library.roots[0].path.to_string_lossy().into_owned();
        let (reads_tx, reads) = unbounded();
        let (resume, wait) = bounded(0);
        *library_tree::COVER_PROBE.lock().unwrap() = Some(library_tree::CoverProbe {
            dir: library.roots[0].path.join("Artist/Album"),
            reads: reads_tx,
            resume: Some(wait),
        });
        let tree =
            std::thread::spawn(move || {
                library_tree::build_library_tree_flat_binary::<
                    std::collections::hash_map::RandomState,
                >(&library, LibrarySortMode::Year, None)
            });
        reads
            .recv_timeout(Duration::from_secs(5))
            .expect("tree is reading the cover");
        for command in [
            BridgeLibraryCommand::AppendArtistByKey {
                artist: "Artist".into(),
            },
            BridgeLibraryCommand::AppendRootByPath { root },
            BridgeLibraryCommand::AppendAllTracks,
            BridgeLibraryCommand::QueueItems {
                items: vec![LibraryQueueItem::Artist("Artist".into())],
                placement: QueuePlacement::Append,
            },
        ] {
            runtime.handle_command(BridgeCommand::Library(command), &events);
        }
        runtime.handle_command(
            BridgeCommand::Playback(BridgePlaybackCommand::Pause),
            &events,
        );
        assert!(matches!(engine.try_recv(), Ok(PlaybackCommand::Pause)));
        for _ in 0..4 {
            apply_next_import_result(&mut runtime, &events);
        }
        assert_eq!(runtime.state.queue.len(), album.len() * 4);
        for queued in runtime.state.queue.chunks(album.len()) {
            assert_eq!(queued, album);
        }
        assert!(reads.is_empty(), "only the tree looks for covers");
        drop(resume);
        tree.join().unwrap();
        *library_tree::COVER_PROBE.lock().unwrap() = None;
        std::fs::remove_dir_all(dir).unwrap();
    }

    fn play_next_items(
        runtime: &mut BridgeLoopRuntime,
        items: Vec<LibraryQueueItem>,
        event_tx: &Sender<BridgeEvent>,
    ) {
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::QueueItems {
                items,
                placement: QueuePlacement::PlayNext,
            }),
            event_tx,
        );
        apply_next_import_result(runtime, event_tx);
    }

    #[test]
    fn play_next_from_the_library_appends_the_rows_marked_after_the_marks_as_one_step() {
        use crate::playback::PlayNextRestore;

        let _guard = test_guard();
        let (mut runtime, engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
        let (dir, album) = play_next_library(&mut runtime, "play-next-library", 2);
        // The album's first track is queued already, and row 2 is marked.
        let queue = vec![p("/music/a.flac"), album[0].clone(), p("/music/c.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        engine_events
            .send(marks_reported(&[2], runtime.playback.queue_commands_sent()))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        let _ = queue_ops(&engine_rx);
        let before = queue_state(&runtime);

        // The album row's Play Next.
        play_next_items(
            &mut runtime,
            vec![LibraryQueueItem::Album {
                artist: "Artist".to_string(),
                album: "Album".to_string(),
            }],
            &event_tx,
        );
        let mut after = queue.clone();
        after.extend(album.iter().cloned());
        // The track queued already is there twice, its second copy marked.
        assert_eq!(runtime.state.queue, after);
        assert_eq!(marks_shown(&runtime), [2, 3, 4]);
        // The engine adds and marks the rows in one edit, which it counts.
        assert_eq!(
            queue_ops(&engine_rx),
            [format!("AddToQueuePlayNext({album:?})")]
        );
        // A report from before the engine marked them leaves the marks.
        engine_events
            .send(marks_reported(
                &[2],
                runtime.playback.queue_commands_sent() - 1,
            ))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(marks_shown(&runtime), [2, 3, 4]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::PlayedNext));

        // One undo takes the rows out with their marks.
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(queue_state(&runtime), before);
        assert_eq!(queue_ops(&engine_rx), ["RemoveMany([3, 4])"]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.redo_kind, Some(QueueUndoKind::PlayedNext));

        // Its redo puts both back, and is the same kind of step to undo.
        runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
        assert_eq!(runtime.state.queue, after);
        assert_eq!(marks_shown(&runtime), [2, 3, 4]);
        let restores: Vec<PlayNextRestore> = engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::RestoreQueue { play_next, .. } => Some(play_next),
                _ => None,
            })
            .collect();
        assert_eq!(
            restores,
            [PlayNextRestore::Reinserted {
                rows: vec![3, 4],
                before: vec![2, 3, 4],
            }]
        );
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::PlayedNext));
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(queue_state(&runtime), before);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn play_next_into_an_empty_queue_loads_the_tracks_and_marks_all_but_the_open_one() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, _engine_events, event_tx, _) = play_next_runtime(0);
        let (dir, album) = play_next_library(&mut runtime, "play-next-empty", 3);

        play_next_items(
            &mut runtime,
            vec![LibraryQueueItem::Paths(album.clone())],
            &event_tx,
        );
        assert_eq!(runtime.state.queue, album);
        // The engine opens the first row, which plays first anyway.
        assert_eq!(
            queue_ops(&engine_rx),
            [
                format!("load {album:?}"),
                "TogglePlayNext([1, 2])".to_string()
            ]
        );
        assert_eq!(marks_shown(&runtime), [1, 2]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::PlayedNext));
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert!(runtime.state.queue.is_empty());
        assert!(marks_shown(&runtime).is_empty());
        let _ = queue_ops(&engine_rx);

        // One track alone loads with nothing to mark.
        play_next_items(
            &mut runtime,
            vec![LibraryQueueItem::Paths(vec![album[0].clone()])],
            &event_tx,
        );
        assert_eq!(runtime.state.queue, [album[0].clone()]);
        assert_eq!(queue_ops(&engine_rx), [format!("load {:?}", [&album[0]])]);
        assert!(marks_shown(&runtime).is_empty());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_redo_clears_the_queue_again_and_its_undo_brings_it_back() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(1))),
            &event_tx,
        );
        runtime.state.playback.current_queue_index = Some(2);
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        runtime.state.playback.current_queue_index = None;
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        // The engine has C open again, stopped, so it reports no row.
        runtime.state.playback.current = Some(queue[2].clone());
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Replaced), "the step below");
        assert_eq!(offer.redo_kind, Some(QueueUndoKind::Cleared));
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
        assert!(runtime.state.queue.is_empty());
        assert_eq!(runtime.state.selected_queue_index, None);
        assert_eq!(queue_ops(&engine_rx), ["ClearQueue"]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.redo_id, 0, "a redo applies once");
        assert_eq!(offer.kind, Some(QueueUndoKind::Cleared));

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(1));
        // The track that was open when the redo was made.
        assert_eq!(restored_queues(&engine_rx), vec![(queue, 2)]);
    }

    #[test]
    fn a_redo_removes_the_rows_again_and_the_selection_follows() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue: Vec<PathBuf> = ["a", "b", "c", "d", "e"]
            .iter()
            .map(|name| p(&format!("/music/{name}.flac")))
            .collect();
        replace_queue(&mut runtime, &queue, &event_tx);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(4))),
            &event_tx,
        );
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::RemoveMany(vec![3, 0, 1])),
            &event_tx,
        );
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(4));
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.redo_kind, Some(QueueUndoKind::Removed));
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
        assert_eq!(
            runtime.state.queue,
            vec![queue[2].clone(), queue[4].clone()]
        );
        assert_eq!(runtime.state.selected_queue_index, Some(1));
        assert_eq!(queue_ops(&engine_rx), ["RemoveMany([0, 1, 3])"]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(
            (offer.kind, offer.redo_id),
            (Some(QueueUndoKind::Removed), 0)
        );
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
    }

    #[test]
    fn a_redo_of_a_replacement_brings_back_its_queue_without_starting_playback() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceAlbumByKey {
                artist: "Artist".to_string(),
                album: "Album".to_string(),
            }),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        assert_eq!(runtime.state.queue, album);
        // The album's second track plays, and its first is selected.
        runtime.state.playback.current_queue_index = Some(1);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(0))),
            &event_tx,
        );
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        // The engine stops in the restored queue.
        runtime.state.playback.current_queue_index = Some(1);
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Select(Some(2))),
            &event_tx,
        );
        let redo = runtime.state.snapshot(false).queue_undo;
        assert_eq!(
            redo.redo_kind,
            Some(QueueUndoKind::Replaced),
            "a selection keeps it"
        );
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_redo(redo.redo_id), &event_tx);
        assert_eq!(runtime.state.queue, album);
        assert_eq!(runtime.state.selected_queue_index, Some(0));
        // The album comes back as an undo brings a queue back, at the row
        // that was current before the undo, and nothing starts playing.
        assert_eq!(
            queue_ops(&engine_rx),
            [format!(
                "{:?}",
                PlaybackCommand::RestoreQueue {
                    paths: album.clone(),
                    current: 1,
                    play_next: crate::playback::PlayNextRestore::Rows(Vec::new()),
                }
            )]
        );
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(
            (offer.kind, offer.redo_id),
            (Some(QueueUndoKind::Replaced), 0)
        );

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(2));
        assert_eq!(restored_queues(&engine_rx), vec![(queue, 1)]);
    }

    #[test]
    fn a_stale_redo_is_refused_and_leaves_the_queue_alone() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, _event_tx, _album) = queue_order_runtime();
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let warnings = || -> Vec<String> {
            event_rx
                .try_iter()
                .filter_map(|event| match event {
                    BridgeEvent::Error(error)
                        if error.category == ErrorCategory::Playback
                            && error.severity == ErrorSeverity::Warning =>
                    {
                        Some(error.message)
                    }
                    BridgeEvent::Error(error) => Some(format!("unexpected: {error:?}")),
                    _ => None,
                })
                .collect()
        };
        replace_queue(&mut runtime, &[p("/music/a.flac")], &event_tx);
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        let redo = runtime.state.snapshot(false).queue_undo.redo_id;
        assert_ne!(redo, 0);
        // Another change after the undo withdraws the redo.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Append(vec![p("/music/new.flac")])),
            &event_tx,
        );
        assert_eq!(runtime.state.snapshot(false).queue_undo.redo_id, 0);
        let _ = warnings();
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_redo(redo), &event_tx);
        assert_eq!(
            runtime.state.queue,
            vec![p("/music/a.flac"), p("/music/new.flac")]
        );
        assert!(queue_ops(&engine_rx).is_empty());
        assert_eq!(warnings(), [queue_undo::STALE_REDO_MESSAGE]);
        // An undo's ID is no redo's.
        runtime.handle_command(ui_redo(undo), &event_tx);
        assert_eq!(warnings(), [queue_undo::STALE_REDO_MESSAGE]);
    }

    #[test]
    fn a_stale_undo_is_refused_and_leaves_the_queue_alone() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, _event_tx, _album) = queue_order_runtime();
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let errors = || -> Vec<String> {
            event_rx
                .try_iter()
                .filter_map(|event| match event {
                    // A refused undo changes nothing, so it is a warning
                    // about the queue.
                    BridgeEvent::Error(error)
                        if error.category == ErrorCategory::Playback
                            && error.severity == ErrorSeverity::Warning =>
                    {
                        Some(error.message)
                    }
                    BridgeEvent::Error(error) => Some(format!("unexpected: {error:?}")),
                    _ => None,
                })
                .collect()
        };
        replace_queue(&mut runtime, &[p("/music/a.flac")], &event_tx);
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let cleared = runtime.state.snapshot(false).queue_undo.offer_id;
        // Another change after the clear is the one to undo first.
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Append(vec![p("/music/new.flac")])),
            &event_tx,
        );
        assert_eq!(
            runtime.state.snapshot(false).queue_undo.kind,
            Some(QueueUndoKind::Added)
        );
        let _ = errors();
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(cleared), &event_tx);
        assert_eq!(runtime.state.queue, vec![p("/music/new.flac")]);
        assert!(restored_queues(&engine_rx).is_empty());
        assert_eq!(errors(), [queue_undo::STALE_UNDO_MESSAGE]);

        // So does a newer destructive change, which is offered instead.
        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        let newer = runtime.state.snapshot(false).queue_undo.offer_id;
        replace_queue(&mut runtime, &[p("/music/b.flac")], &event_tx);
        assert_eq!(
            runtime.state.snapshot(false).queue_undo.kind,
            Some(QueueUndoKind::Replaced),
            "the empty queue it replaced"
        );
        runtime.handle_command(ui_undo(newer), &event_tx);
        assert_eq!(runtime.state.queue, vec![p("/music/b.flac")]);
        assert_eq!(errors(), [queue_undo::STALE_UNDO_MESSAGE]);
    }

    /// The queue, the selected row and the rows marked to play next, as
    /// the bridge shows them.
    fn queue_state(runtime: &BridgeLoopRuntime) -> (Vec<PathBuf>, Option<usize>, Vec<usize>) {
        (
            runtime.state.queue.clone(),
            runtime.state.selected_queue_index,
            marks_shown(runtime),
        )
    }

    fn queue_command(runtime: &mut BridgeLoopRuntime, command: BridgeQueueCommand) {
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(64);
        runtime.handle_command(BridgeCommand::Queue(command), &event_tx);
    }

    #[test]
    fn undo_walks_a_mixed_history_back_and_redo_walks_it_forward_again() {
        use QueueUndoKind::{Added, Cleared, Moved, Removed, Replaced};

        let _guard = test_guard();
        let (mut runtime, engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
        let names = |names: &[&str]| -> Vec<PathBuf> {
            names
                .iter()
                .map(|name| p(&format!("/music/{name}.flac")))
                .collect()
        };
        assert!(runtime.state.queue.is_empty());
        assert_eq!(runtime.state.queue_undo.state(), QueueUndoState::default());
        // What the queue was before each step, and at the end.
        let mut states = vec![queue_state(&runtime)];
        let kinds = [Added, Added, Removed, Moved, Replaced, Cleared];
        let step = |runtime: &mut BridgeLoopRuntime, command, kind| {
            queue_command(runtime, command);
            assert_eq!(runtime.state.queue_undo.state().kind, Some(kind));
        };

        step(
            &mut runtime,
            BridgeQueueCommand::Append(names(&["a", "b", "c"])),
            Added,
        );
        // C is marked to play next, and A selected; neither is a step.
        engine_events
            .send(marks_reported(&[2], runtime.playback.queue_commands_sent()))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        queue_command(&mut runtime, BridgeQueueCommand::Select(Some(0)));
        states.push(queue_state(&runtime));
        assert_eq!(states[1], (names(&["a", "b", "c"]), Some(0), vec![2]));

        // X goes before B, as a drop or Ctrl+Enter puts it.
        let revision = runtime.state.queue_sync.revision();
        step(
            &mut runtime,
            BridgeQueueCommand::InsertAt {
                revision,
                at: 1,
                tracks: names(&["x"]),
            },
            Added,
        );
        states.push(queue_state(&runtime));
        assert_eq!(states[2], (names(&["a", "x", "b", "c"]), Some(0), vec![3]));

        step(
            &mut runtime,
            BridgeQueueCommand::RemoveMany(vec![0]),
            Removed,
        );
        states.push(queue_state(&runtime));
        assert_eq!(states[3], (names(&["x", "b", "c"]), Some(0), vec![2]));

        step(
            &mut runtime,
            BridgeQueueCommand::Move { from: 0, to: 2 },
            Moved,
        );
        states.push(queue_state(&runtime));
        assert_eq!(states[4], (names(&["b", "c", "x"]), Some(2), vec![1]));

        step(
            &mut runtime,
            BridgeQueueCommand::Replace {
                tracks: names(&["r", "s"]),
                autoplay: false,
            },
            Replaced,
        );
        states.push(queue_state(&runtime));
        assert_eq!(states[5], (names(&["r", "s"]), Some(0), Vec::new()));

        step(&mut runtime, BridgeQueueCommand::Clear, Cleared);
        states.push(queue_state(&runtime));
        assert_eq!(states[6], (Vec::new(), None, Vec::new()));

        // Undo walks back step by step, naming each.
        let _ = engine_rx.try_iter().count();
        for done in (1..states.len()).rev() {
            let offer = runtime.state.snapshot(false).queue_undo;
            assert_eq!(offer.kind, Some(kinds[done - 1]), "undo of step {done}");
            runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
            assert_eq!(
                queue_state(&runtime),
                states[done - 1],
                "undo of step {done}"
            );
            assert_eq!(
                runtime.state.snapshot(false).queue_undo.redo_kind,
                Some(kinds[done - 1])
            );
        }
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!((offer.offer_id, offer.kind), (0, None));
        // Nothing started playing on the way.
        let ops = queue_ops(&engine_rx);
        assert!(
            !ops.iter()
                .any(|op| op.starts_with("play") || op.starts_with("start")),
            "{ops:?}"
        );

        // Redo walks forward again.
        for done in 1..states.len() {
            let offer = runtime.state.snapshot(false).queue_undo;
            assert_eq!(
                offer.redo_kind,
                Some(kinds[done - 1]),
                "redo of step {done}"
            );
            runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
            assert_eq!(queue_state(&runtime), states[done], "redo of step {done}");
            assert_eq!(
                runtime.state.snapshot(false).queue_undo.kind,
                Some(kinds[done - 1])
            );
        }
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!((offer.redo_id, offer.redo_kind), (0, None));
        let ops = queue_ops(&engine_rx);
        assert!(
            !ops.iter()
                .any(|op| op.starts_with("play") || op.starts_with("start")),
            "{ops:?}"
        );

        // Back two steps and a new change: the steps to redo go, and the
        // ones below stay to undo.
        for _ in 0..2 {
            let id = runtime.state.snapshot(false).queue_undo.offer_id;
            runtime.handle_command(ui_undo(id), &event_tx);
        }
        assert_eq!(queue_state(&runtime), states[4]);
        step(
            &mut runtime,
            BridgeQueueCommand::Append(names(&["n"])),
            Added,
        );
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!((offer.redo_id, offer.redo_kind), (0, None));
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, states[4].0);
        assert_eq!(runtime.state.snapshot(false).queue_undo.kind, Some(Moved));
    }

    #[test]
    fn a_redone_addition_selects_the_rows_it_adds() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        let revision = runtime.state.queue_sync.revision();
        let added = vec![p("/music/x.flac"), p("/music/y.flac")];
        queue_command(
            &mut runtime,
            BridgeQueueCommand::InsertAt {
                revision,
                at: 1,
                tracks: added.clone(),
            },
        );
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        let _ = queue_ops(&engine_rx);

        let redo = runtime.state.snapshot(false).queue_undo.redo_id;
        runtime.handle_command(ui_redo(redo), &event_tx);
        assert_eq!(
            runtime.state.queue,
            [vec![queue[0].clone()], added, vec![queue[1].clone()]].concat()
        );
        // The rows come back as an undo brings rows back, without playing.
        assert_eq!(restored_queues(&engine_rx).len(), 1);
        let restored = runtime.state.snapshot(false).queue_undo.restored;
        let restored = restored.expect("the added rows");
        assert_eq!((restored.id, restored.ranges), (redo, vec![(1, 2)]));
    }

    #[test]
    fn a_folder_import_is_one_step_to_undo_and_redo() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let dir =
            std::env::temp_dir().join(format!("ferrous-queue-undo-folder-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let dir = std::fs::canonicalize(&dir).expect("canonical dir");
        let tracks: Vec<PathBuf> = (1..=3)
            .map(|track| {
                let path = dir.join(format!("{track:02}.flac"));
                std::fs::write(&path, b"stub").expect("fixture track");
                path
            })
            .collect();
        let existing = vec![p("/music/a.flac")];
        replace_queue(&mut runtime, &existing, &event_tx);
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AddTrack(dir.clone())),
            &event_tx,
        );
        apply_next_import_result(&mut runtime, &event_tx);
        let imported = [existing.clone(), tracks].concat();
        assert_eq!(runtime.state.queue, imported);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Added));
        let _ = queue_ops(&engine_rx);

        // One undo takes the whole folder out, as Delete would.
        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, existing);
        assert_eq!(queue_ops(&engine_rx), ["RemoveMany([1, 2, 3])"]);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Replaced));
        assert_eq!(offer.redo_kind, Some(QueueUndoKind::Added));

        runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
        assert_eq!(runtime.state.queue, imported);
        let restored = runtime.state.snapshot(false).queue_undo.restored;
        assert_eq!(restored.expect("the folder").ranges, vec![(1, 3)]);
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn undoing_what_filled_an_empty_queue_empties_it_and_stops() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let tracks = vec![p("/music/a.flac"), p("/music/b.flac")];
        let fills = [
            BridgeQueueCommand::Append(tracks.clone()),
            BridgeQueueCommand::InsertAt {
                revision: 0,
                at: 0,
                tracks: tracks.clone(),
            },
            // Opening files, or playing an album, with nothing queued.
            BridgeQueueCommand::Replace {
                tracks: tracks.clone(),
                autoplay: true,
            },
        ];
        for fill in fills {
            let case = format!("{fill:?}");
            queue_command(&mut runtime, fill);
            assert_eq!(runtime.state.queue, tracks, "{case}");
            runtime.state.playback.state = PlaybackState::Playing;
            runtime.state.playback.current = Some(tracks[0].clone());
            runtime.state.playback.current_queue_index = Some(0);
            let offer = runtime.state.snapshot(false).queue_undo;
            let _ = queue_ops(&engine_rx);

            runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
            assert!(runtime.state.queue.is_empty(), "{case}");
            assert_eq!(runtime.state.selected_queue_index, None, "{case}");
            assert_eq!(queue_ops(&engine_rx), ["ClearQueue"], "{case}");
            let offer = runtime.state.snapshot(false).queue_undo;
            assert_eq!((offer.offer_id, offer.kind), (0, None), "{case}");
            assert_ne!(offer.redo_id, 0, "{case}");
            runtime.state.playback = PlaybackSnapshot::default();

            // A redo brings the rows back stopped, and its undo empties
            // the queue again.
            runtime.handle_command(ui_redo(offer.redo_id), &event_tx);
            assert_eq!(runtime.state.queue, tracks, "{case}");
            assert_eq!(restored_queues(&engine_rx), vec![(tracks.clone(), 0)]);
            let undo = runtime.state.snapshot(false).queue_undo.offer_id;
            runtime.handle_command(ui_undo(undo), &event_tx);
            assert!(runtime.state.queue.is_empty(), "{case}");
            let _ = queue_ops(&engine_rx);
            // The next case starts with no history.
            runtime.state.queue_undo.forget();
        }
    }

    #[test]
    fn undoing_an_addition_moves_the_selection_as_delete_does() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        queue_command(&mut runtime, BridgeQueueCommand::Select(Some(0)));
        queue_command(
            &mut runtime,
            BridgeQueueCommand::Append(vec![p("/music/c.flac")]),
        );
        // The added row is selected; Delete of it selects B, and so does
        // the UI, which takes the row out as Delete does.
        queue_command(&mut runtime, BridgeQueueCommand::Select(Some(2)));
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;

        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(runtime.state.selected_queue_index, Some(1));
        // No rows came back for the UI to select instead.
        let snapshot = runtime.state.snapshot(false);
        let restored = snapshot.queue_undo.restored.expect("the undo");
        assert_eq!((restored.id, restored.ranges), (undo, Vec::new()));
    }

    #[test]
    fn undoing_an_addition_that_holds_the_playing_row_removes_it_as_delete_does() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        replace_queue(&mut runtime, &queue, &event_tx);
        let added = vec![p("/music/c.flac"), p("/music/d.flac")];
        queue_command(&mut runtime, BridgeQueueCommand::Append(added.clone()));
        // C plays.
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.state.playback.current = Some(added[0].clone());
        runtime.state.playback.current_queue_index = Some(2);
        let offer = runtime.state.snapshot(false).queue_undo;
        assert_eq!(offer.kind, Some(QueueUndoKind::Added));
        let _ = queue_ops(&engine_rx);

        runtime.handle_command(ui_undo(offer.offer_id), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        // The engine gets what Delete of the rows sends, and another row
        // takes the playing row's place as it does for Delete.
        assert_eq!(queue_ops(&engine_rx), ["RemoveMany([2, 3])"]);
        assert_eq!(runtime.state.playback.current_queue_index, None);
        let redo = runtime.state.snapshot(false).queue_undo;
        assert_eq!(redo.redo_kind, Some(QueueUndoKind::Added));
    }

    #[test]
    fn undos_sent_back_to_back_find_the_playing_row_though_the_engine_reports_late() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
        let (a, b, c) = (p("/music/a.flac"), p("/music/b.flac"), p("/music/c.flac"));
        let queue = vec![a.clone(), b.clone(), a.clone(), c.clone()];
        replace_queue(&mut runtime, &queue, &event_tx);
        // The second A plays, and C is marked to play next.
        let playing = |row: usize, play_next: &[usize], queue_commands: u64| {
            PlaybackEvent::Snapshot(PlaybackSnapshot {
                state: PlaybackState::Playing,
                current: Some(a.clone()),
                current_queue_index: Some(row),
                play_next: play_next.into(),
                queue_commands,
                ..PlaybackSnapshot::default()
            })
        };
        engine_events
            .send(playing(2, &[3], runtime.playback.queue_commands_sent()))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        queue_command(&mut runtime, BridgeQueueCommand::Remove(0));
        queue_command(&mut runtime, BridgeQueueCommand::Remove(0));
        assert_eq!(runtime.state.queue, vec![a.clone(), c.clone()]);
        assert_eq!(marks_shown(&runtime), [1]);
        // The engine reports the second removal: A plays at row 0.
        let reported = runtime.playback.queue_commands_sent();
        engine_events.send(playing(0, &[1], reported)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        let _ = engine_rx.try_iter().count();

        // Two undos, each sent once the snapshot of the one before offers
        // the next; the engine's snapshot from before them arrives between.
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, vec![b.clone(), a.clone(), c.clone()]);
        engine_events.send(playing(0, &[1], reported)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(marks_shown(&runtime), [2], "a stale report keeps the marks");
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        assert_eq!(marks_shown(&runtime), [3]);
        // Each undo named the row of the A that plays, the second one too,
        // not the first A or the row the late snapshot named.
        assert_eq!(
            restored_queues(&engine_rx),
            vec![(vec![b, a.clone(), c], 1), (queue.clone(), 2)]
        );
        assert_eq!(runtime.state.playback.current_queue_index, Some(2));

        // Two redos back to back take both rows out again.
        let redo = runtime.state.snapshot(false).queue_undo.redo_id;
        runtime.handle_command(ui_redo(redo), &event_tx);
        let redo = runtime.state.snapshot(false).queue_undo.redo_id;
        runtime.handle_command(ui_redo(redo), &event_tx);
        assert_eq!(runtime.state.queue, queue[2..]);
        assert_eq!(runtime.state.playback.current_queue_index, Some(0));
        assert_eq!(marks_shown(&runtime), [1]);
    }

    /// The engine's report that `current` is paused at `row`, made once it
    /// had applied `queue_commands` edits.
    fn paused_at(current: &Path, row: usize, queue_commands: u64) -> PlaybackEvent {
        PlaybackEvent::Snapshot(PlaybackSnapshot {
            state: PlaybackState::Paused,
            current: Some(current.to_path_buf()),
            current_queue_index: Some(row),
            queue_commands,
            ..PlaybackSnapshot::default()
        })
    }

    #[test]
    fn an_engine_snapshot_from_before_an_edit_keeps_the_playing_row_on_its_copy() {
        let _guard = test_guard();
        let (a, b, x) = (p("/music/a.flac"), p("/music/b.flac"), p("/music/x.flac"));
        // The edit, given the revision the UI shows; the queue it leaves;
        // and the row of the second A then.
        type Case = (
            &'static str,
            fn(u64) -> BridgeQueueCommand,
            Vec<PathBuf>,
            usize,
        );
        let cases: [Case; 5] = [
            (
                "move",
                |_| BridgeQueueCommand::Move { from: 1, to: 2 },
                vec![a.clone(), a.clone(), b.clone()],
                1,
            ),
            (
                "move rows",
                |_| BridgeQueueCommand::MoveRows {
                    rows: vec![1],
                    to: RowsMove::Before(3),
                },
                vec![a.clone(), a.clone(), b.clone()],
                1,
            ),
            (
                "remove",
                |_| BridgeQueueCommand::RemoveMany(vec![1]),
                vec![a.clone(), a.clone()],
                1,
            ),
            (
                "insert",
                |revision| BridgeQueueCommand::InsertAt {
                    revision,
                    at: 0,
                    tracks: vec![p("/music/x.flac")],
                },
                vec![x.clone(), a.clone(), b.clone(), a.clone()],
                3,
            ),
            (
                "append to play next",
                |_| BridgeQueueCommand::AppendPlayNext(vec![p("/music/x.flac")]),
                vec![a.clone(), b.clone(), a.clone(), x.clone()],
                2,
            ),
        ];
        for (case, command, edited, row) in cases {
            let (mut runtime, _engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
            replace_queue(&mut runtime, &[a.clone(), b.clone(), a.clone()], &event_tx);
            // The second A is paused.
            let before = runtime.playback.queue_commands_sent();
            engine_events.send(paused_at(&a, 2, before)).unwrap();
            runtime.pump_bridge_events(&event_tx);
            let revision = runtime.state.queue_sync.revision();
            queue_command(&mut runtime, command(revision));
            assert_eq!(runtime.state.queue, edited, "{case}");
            assert_eq!(
                runtime.state.playback.current_queue_index,
                Some(row),
                "{case}"
            );
            // A snapshot the engine sent before it applied the edit names
            // the row the A had then.
            engine_events.send(paused_at(&a, 2, before)).unwrap();
            runtime.pump_bridge_events(&event_tx);
            assert_eq!(
                runtime.state.snapshot(false).playback.current_queue_index,
                Some(row),
                "{case}"
            );
            // Once the engine applied it, it reports the row itself.
            let sent = runtime.playback.queue_commands_sent();
            engine_events.send(paused_at(&a, row, sent)).unwrap();
            runtime.pump_bridge_events(&event_tx);
            assert_eq!(
                runtime.state.playback.current_queue_index,
                Some(row),
                "{case}"
            );
        }
    }

    #[test]
    fn an_engine_snapshot_from_before_an_undo_keeps_the_playing_row_on_its_copy() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
        let (a, b) = (p("/music/a.flac"), p("/music/b.flac"));
        let queue = vec![a.clone(), b.clone(), a.clone()];
        replace_queue(&mut runtime, &queue, &event_tx);
        engine_events
            .send(paused_at(&a, 2, runtime.playback.queue_commands_sent()))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        queue_command(&mut runtime, BridgeQueueCommand::Remove(1));
        let removed = runtime.playback.queue_commands_sent();
        engine_events.send(paused_at(&a, 1, removed)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(runtime.state.playback.current_queue_index, Some(1));

        // The undo puts B back before the A; the engine's report of the
        // removal arrives after it.
        let undo = runtime.state.snapshot(false).queue_undo.offer_id;
        runtime.handle_command(ui_undo(undo), &event_tx);
        assert_eq!(runtime.state.queue, queue);
        engine_events.send(paused_at(&a, 1, removed)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        assert_eq!(
            runtime.state.snapshot(false).playback.current_queue_index,
            Some(2)
        );
    }

    #[test]
    fn a_track_change_from_before_an_edit_marks_the_row_the_engine_went_to() {
        let _guard = test_guard();
        let (mut runtime, _engine_rx, engine_events, event_tx, _) = play_next_runtime(0);
        let (a, b) = (p("/music/a.flac"), p("/music/b.flac"));
        replace_queue(
            &mut runtime,
            &[a.clone(), b.clone(), a.clone(), b.clone()],
            &event_tx,
        );
        let before = runtime.playback.queue_commands_sent();
        engine_events.send(paused_at(&a, 0, before)).unwrap();
        runtime.pump_bridge_events(&event_tx);
        // The last B moves to the top while the engine goes on to the B
        // after the playing A, before it applies the move.
        queue_command(&mut runtime, BridgeQueueCommand::Move { from: 3, to: 0 });
        assert_eq!(runtime.state.playback.current_queue_index, Some(1));
        engine_events
            .send(PlaybackEvent::track_change(
                b.clone(),
                1,
                TrackChangeKind::Gapless,
                2,
                &PlaybackSnapshot {
                    state: PlaybackState::Playing,
                    queue_commands: before,
                    ..PlaybackSnapshot::default()
                },
            ))
            .unwrap();
        runtime.pump_bridge_events(&event_tx);
        // The B it plays is the one after the A, row 2 now.
        assert_eq!(
            runtime.state.snapshot(false).playback.current_queue_index,
            Some(2)
        );
    }

    #[test]
    fn a_ui_that_asks_for_a_snapshot_gets_the_whole_queue() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        // The UI has the queue the bridge started with.
        assert!(runtime.emit_snapshot(&event_tx));
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Queue(BridgeQueueCommand::Append(vec![p(
                "/music/a.flac",
            )]))),
            &event_tx,
        );
        let edited = emitted_snapshots(&event_rx).pop().expect("a snapshot");
        assert!(matches!(
            edited.queue_update,
            Some(QueueUpdate::Edits { .. })
        ));

        runtime.handle_command(BridgeCommand::RequestSnapshot, &event_tx);
        let resync = emitted_snapshots(&event_rx).pop().expect("a snapshot");
        assert_eq!(
            resync.queue_update,
            Some(QueueUpdate::Full(vec![p("/music/a.flac")]))
        );
        assert_eq!(resync.queue_revision, edited.queue_revision);
    }

    /// A folder of stub tracks, canonicalized like import results.
    fn rename_fixture(name: &str, files: &[&str]) -> (PathBuf, Vec<PathBuf>) {
        let dir = std::env::temp_dir().join(format!(
            "ferrous-import-rename-{name}-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let dir = std::fs::canonicalize(dir).expect("canonical dir");
        let paths = files
            .iter()
            .map(|file| {
                let path = dir.join(file);
                std::fs::write(&path, file.as_bytes()).expect("fixture track");
                path
            })
            .collect();
        (dir, paths)
    }

    /// Rename files on disk through temporary names, as the tag editor does
    /// when a target is another file's source, and return the rename map.
    fn rename_files(dir: &Path, pairs: &[(&str, &str)]) -> PathRenames {
        let pairs: Vec<_> = pairs
            .iter()
            .map(|(old, new)| (dir.join(old), dir.join(new)))
            .collect();
        for (old, _) in &pairs {
            std::fs::rename(old, old.with_extension("staged")).expect("stage rename");
        }
        for (old, new) in &pairs {
            std::fs::rename(old.with_extension("staged"), new).expect("finish rename");
        }
        pairs.into_iter().collect()
    }

    /// A case's name, the files it selects, and its renames.
    type RenameCase = (
        &'static str,
        [&'static str; 2],
        [(&'static str, &'static str); 2],
    );

    /// Renumbering `01 -> 02, 02 -> 03` and swapping `a <-> b` both rename a
    /// file to another selected file's old name.
    const OVERLAPPING_RENAMES: [RenameCase; 2] = [
        (
            "renumber",
            ["01.flac", "02.flac"],
            [("01.flac", "02.flac"), ("02.flac", "03.flac")],
        ),
        (
            "swap",
            ["a.flac", "b.flac"],
            [("a.flac", "b.flac"), ("b.flac", "a.flac")],
        ),
    ];

    fn queued_tracks(engine_rx: &Receiver<PlaybackCommand>) -> Vec<Vec<PathBuf>> {
        engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::LoadQueue(tracks) | PlaybackCommand::AddToQueue(tracks) => {
                    Some(tracks)
                }
                _ => None,
            })
            .collect()
    }

    #[test]
    fn an_import_that_reads_after_overlapping_renames_keeps_its_paths() {
        let _guard = test_guard();
        for (name, files, pairs) in OVERLAPPING_RENAMES {
            let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
            let (dir, _) = rename_fixture(&format!("after-{name}"), &files);
            let gate = runtime.imports.gate();
            // The worker waits for the rename in progress before it reads the
            // folder.
            let renames = gate.rename(|| {
                runtime.handle_command(
                    BridgeCommand::Library(BridgeLibraryCommand::AppendAlbum(vec![dir.clone()])),
                    &event_tx,
                );
                let renames = rename_files(&dir, &pairs);
                (renames.clone(), renames)
            });
            apply_next_import_result(&mut runtime, &event_tx);
            apply_next_import_result(&mut runtime, &event_tx);

            let mut after: Vec<_> = pairs.iter().map(|(_, new)| dir.join(new)).collect();
            after.sort();
            let mut renamed_twice = after.clone();
            for path in &mut renamed_twice {
                crate::playback::remap_path(path, &renames);
            }
            assert_ne!(
                after, renamed_twice,
                "{name}: the case must tell them apart"
            );
            assert_eq!(runtime.state.queue, after, "{name}");
            assert_eq!(queued_tracks(&engine_rx), vec![after], "{name}");
            let _ = std::fs::remove_dir_all(dir);
        }
    }

    #[test]
    fn queue_entries_imported_before_overlapping_renames_are_renamed_once() {
        let _guard = test_guard();
        for (name, files, pairs) in OVERLAPPING_RENAMES {
            let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
            let (dir, before) = rename_fixture(&format!("before-{name}"), &files);
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::AppendAlbum(vec![dir.clone()])),
                &event_tx,
            );
            let finished = runtime
                .imports
                .results
                .recv_timeout(Duration::from_secs(5))
                .expect("import result");
            let renames = runtime.imports.gate().rename(|| {
                let renames = rename_files(&dir, &pairs);
                (renames.clone(), renames)
            });
            runtime.handle_wake(BridgeLoopWake::Import(finished), &event_tx);
            assert_eq!(
                runtime.state.queue, before,
                "{name}: added before the rename"
            );
            apply_next_import_result(&mut runtime, &event_tx);

            let after: Vec<_> = pairs.iter().map(|(_, new)| dir.join(new)).collect();
            assert_eq!(runtime.state.queue, after, "{name}");
            let commands: Vec<_> = engine_rx.try_iter().collect();
            assert!(
                matches!(
                    commands.as_slice(),
                    [
                        PlaybackCommand::LoadQueue(added) | PlaybackCommand::AddToQueue(added),
                        PlaybackCommand::RemapPaths(sent),
                    ]
                        if *added == before && **sent == renames
                ),
                "{name}: {commands:?}"
            );
            assert!(runtime.imports.results.is_empty());
            let _ = std::fs::remove_dir_all(dir);
        }
    }

    /// Create `playlist` as a FIFO, which blocks the import reading it.
    fn make_fifo(playlist: &Path) {
        use std::os::unix::ffi::OsStrExt;

        let fifo = std::ffi::CString::new(playlist.as_os_str().as_bytes()).expect("fifo path");
        // SAFETY: `fifo` is a NUL-terminated path that outlives the call.
        assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0, "mkfifo");
    }

    /// Open the FIFO `playlist` to write. This waits for the worker to open
    /// it to read, and the worker's read cannot end before the writer closes.
    fn playlist_writer(playlist: &Path) -> std::fs::File {
        std::fs::OpenOptions::new()
            .write(true)
            .open(playlist)
            .expect("open fifo")
    }

    fn playlist_lines(tracks: &[PathBuf]) -> String {
        tracks
            .iter()
            .map(|track| format!("{}\n", track.display()))
            .collect()
    }

    /// Replace `playlist` with a regular file listing `tracks`, so a read
    /// that starts after this does not block.
    fn replace_playlist(playlist: &Path, tracks: &[PathBuf]) {
        let staged = playlist.with_extension("tmp");
        std::fs::write(&staged, playlist_lines(tracks)).expect("playlist");
        std::fs::rename(&staged, playlist).expect("replace playlist");
    }

    /// Rename `pairs` in `dir` while `writer` keeps an import blocked reading
    /// a FIFO, and return the writer. A rename that waited for that read would
    /// wait for the writer this thread holds. So the rename runs on another
    /// thread, and after a generous deadline the test releases the read and
    /// fails instead of hanging.
    fn rename_during_blocked_read(
        gate: Arc<imports::ImportGate>,
        dir: &Path,
        pairs: &[(&'static str, &'static str)],
        writer: std::fs::File,
    ) -> std::fs::File {
        let (renamed_tx, renamed) = unbounded();
        let renamer = {
            let dir = dir.to_path_buf();
            let pairs = pairs.to_vec();
            std::thread::spawn(move || {
                gate.rename(|| ((), rename_files(&dir, &pairs)));
                let _ = renamed_tx.send(());
            })
        };
        if renamed.recv_timeout(Duration::from_secs(10)).is_err() {
            drop(writer);
            renamer.join().expect("rename thread");
            panic!("the rename waited for the blocked read");
        }
        renamer.join().expect("rename thread");
        writer
    }

    #[test]
    fn a_rename_does_not_wait_for_an_import_blocked_on_a_read() {
        use std::io::Write;

        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (dir, before) = rename_fixture("blocked-read", &["01.flac", "02.flac"]);
        let playlist = dir.join("blocked.m3u");
        make_fifo(&playlist);
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AddTrack(playlist.clone())),
            &event_tx,
        );
        let pairs = [("01.flac", "02.flac"), ("02.flac", "03.flac")];
        let mut writer = rename_during_blocked_read(
            runtime.imports.gate(),
            &dir,
            &pairs,
            playlist_writer(&playlist),
        );
        let after: Vec<_> = pairs.iter().map(|(_, new)| dir.join(new)).collect();
        replace_playlist(&playlist, &after);
        // The blocked read gets the playlist as it was before the rename.
        writer
            .write_all(playlist_lines(&before).as_bytes())
            .expect("write fifo");
        drop(writer);
        apply_next_import_result(&mut runtime, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        assert_eq!(runtime.state.queue, after, "the overlapped read was redone");
        assert_eq!(queued_tracks(&engine_rx), vec![after]);
        assert!(runtime.imports.results.is_empty());
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn a_file_renamed_during_its_import_is_queued_under_its_new_name() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (dir, files) = rename_fixture("renamed-during-read", &["old.flac"]);
        let playlist = dir.join("blocked.m3u");
        make_fifo(&playlist);
        // The worker finds `old.flac`, then blocks reading the playlist.
        runtime.handle_command(
            BridgeCommand::Library(BridgeLibraryCommand::AppendAlbum(vec![
                files[0].clone(),
                playlist.clone(),
            ])),
            &event_tx,
        );
        let writer = rename_during_blocked_read(
            runtime.imports.gate(),
            &dir,
            &[("old.flac", "new.flac")],
            playlist_writer(&playlist),
        );
        replace_playlist(&playlist, &[]);
        drop(writer);
        apply_next_import_result(&mut runtime, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);

        let after = vec![dir.join("new.flac")];
        assert_eq!(runtime.state.queue, after, "read again under its new name");
        assert_eq!(queued_tracks(&engine_rx), vec![after]);
        assert!(runtime.imports.results.is_empty());
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn a_file_renamed_while_its_import_waits_is_queued_under_its_new_name() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (dir, files) = rename_fixture("renamed-while-waiting", &["old.flac"]);
        let playlist = dir.join("blocked.m3u");
        make_fifo(&playlist);
        for path in [playlist.clone(), files[0].clone()] {
            runtime.handle_command(
                BridgeCommand::Library(BridgeLibraryCommand::AddTrack(path)),
                &event_tx,
            );
        }
        // The worker blocks on the playlist, so `old.flac` waits behind it.
        let writer = rename_during_blocked_read(
            runtime.imports.gate(),
            &dir,
            &[("old.flac", "new.flac")],
            playlist_writer(&playlist),
        );
        replace_playlist(&playlist, &[]);
        drop(writer);
        for _ in 0..3 {
            apply_next_import_result(&mut runtime, &event_tx);
        }

        let after = vec![dir.join("new.flac")];
        assert_eq!(runtime.state.queue, after, "read under its new name");
        assert_eq!(queued_tracks(&engine_rx), vec![after]);
        assert!(runtime.imports.results.is_empty());
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn a_large_rename_map_applies_at_once() {
        let _guard = test_guard();
        let (mut runtime, engine_rx, event_tx, _album) = queue_order_runtime();
        let (a, b) = (p("/music/large/a.flac"), p("/music/large/b.flac"));
        runtime.state.queue = vec![a.clone(), b.clone()];
        let saved = session_snapshot_for_state(&runtime.state);
        // Far more than one UI command could carry.
        let mut renames: PathRenames = (0..2000)
            .map(|index| {
                (
                    p(&format!("/music/large/track {index:04}.flac")),
                    p(&format!("/music/large/renamed {index:04}.flac")),
                )
            })
            .collect();
        renames.extend([(a.clone(), b.clone()), (b.clone(), a.clone())]);
        runtime.imports.gate().rename(|| ((), renames.clone()));
        apply_next_import_result(&mut runtime, &event_tx);

        assert!(runtime.imports.results.is_empty(), "one message");
        assert_eq!(*saved.queue, [a.clone(), b.clone()]);
        assert_eq!(runtime.state.queue, vec![b, a]);
        let renamed = session_snapshot_for_state(&runtime.state);
        assert_eq!(*renamed.queue, runtime.state.queue);
        assert!(session_save_due(
            Some(&saved),
            &renamed,
            true,
            Duration::ZERO
        ));
        let remaps: Vec<_> = engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::RemapPaths(sent) => Some(sent),
                _ => None,
            })
            .collect();
        assert_eq!(remaps.len(), 1);
        assert_eq!(*remaps[0], renames);
    }

    /// Wait for the bridge to show `volume`, which it takes from the
    /// playback engine after handling the user's command.
    fn wait_for_volume(bridge: &FrontendBridgeHandle, volume: f32) -> bool {
        wait_for_snapshot_matching(bridge, Duration::from_secs(10), |snapshot| {
            (snapshot.playback.volume - volume).abs() < 1e-3
        })
        .is_some()
    }

    #[test]
    fn a_bulk_tag_edit_refresh_does_not_hold_up_playback_commands() {
        let _guard = test_guard();
        let names = (0..200)
            .map(|index| format!("{index:03}.flac"))
            .collect::<Vec<_>>();
        let names = names.iter().map(String::as_str).collect::<Vec<_>>();
        let (dir, edited) = rename_fixture("bulk-edit-refresh", &names);
        // The first file's read waits, like a read from a stalled disk.
        let (read_started, release_read) = crate::library::hold_read(&edited[0]);
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");

        bridge.command(BridgeCommand::Library(
            BridgeLibraryCommand::RefreshEditedPaths(edited),
        ));
        read_started
            .recv_timeout(Duration::from_secs(10))
            .expect("the refresh reads the saved files");
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::Seek(
            Duration::from_secs(30),
        )));
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(
            0.25,
        )));
        let handled = wait_for_volume(&bridge, 0.25);
        drop(release_read);

        assert!(
            handled,
            "the bridge handled the playback commands during the read"
        );
        bridge.command(BridgeCommand::Shutdown);
        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    #[test]
    fn a_bulk_rename_does_not_make_the_bridge_read_the_files() {
        let _guard = test_guard();
        let names = (0..200)
            .map(|index| format!("{index:03}.flac"))
            .collect::<Vec<_>>();
        let names = names.iter().map(String::as_str).collect::<Vec<_>>();
        let (dir, sources) = rename_fixture("bulk-rename-refresh", &names);
        let targets = sources
            .iter()
            .map(|path| path.with_extension("renamed.flac"))
            .collect::<Vec<_>>();
        // Reading a renamed file would wait, like a read from a stalled disk.
        let (_read_started, release_read) = crate::library::hold_read(&targets[0]);
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");

        // Rename the files as the tag editor does, which reads them once
        // they are renamed.
        bridge.import_gate().rename_with_details(|| {
            let mut renames = PathRenames::new();
            let mut details = imports::RenamedDetails::default();
            for (source, target) in sources.iter().zip(&targets) {
                std::fs::rename(source, target).expect("rename fixture");
                renames.insert(source.clone(), target.clone());
                details
                    .indexed
                    .insert(target.clone(), crate::library::read_track_info(target));
            }
            ((), renames, details)
        });
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(
            0.25,
        )));
        let handled = wait_for_volume(&bridge, 0.25);
        drop(release_read);

        assert!(
            handled,
            "the bridge handled the playback command after the renames"
        );
        bridge.command(BridgeCommand::Shutdown);
        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    #[test]
    fn a_tag_editor_rename_shows_what_the_rename_read() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (_library_tx, library_rx) = unbounded();
        runtime.library_rx = library_rx;
        let (event_tx, event_rx) = unbounded();
        let (dir, _) = rename_fixture("tag-editor-rename", &[]);
        let old = dir.join("01 - Old.flac");
        crate::tag_write::write_test_flac(&old, &[("TITLE", "New"), ("TRACKNUMBER", "1")]);
        crate::library::index_tracks_for_test(&dir, std::slice::from_ref(&old));
        // The bridge's copy of the library predates the last save.
        runtime.state.library = Arc::new(LibrarySnapshot {
            roots: vec![LibraryRoot {
                path: dir.clone(),
                name: String::new(),
            }],
            tracks: crate::library::shared_tracks(vec![LibraryTrack {
                path: old.clone(),
                root_path: dir.clone(),
                title: "Old".to_string(),
                ..LibraryTrack::default()
            }]),
            ..LibrarySnapshot::default()
        });
        runtime.state.queue = vec![old.clone()];
        let loaded = crate::tag_editor::serialize_load_response(
            &crate::tag_editor::load_rows_for_paths(std::slice::from_ref(&old)),
        )
        .expect("rows");
        let request = crate::tag_editor::parse_rename_request(&loaded).expect("request");

        let response = ffi::rename_through_gate(&runtime.imports.gate(), request);
        apply_next_import_result(&mut runtime, &event_tx);

        let new = dir.join("01 - New.flac");
        assert_eq!(
            response.successful_paths,
            vec![new.to_string_lossy().into_owned()]
        );
        assert_eq!(runtime.state.queue, vec![new.clone()]);
        let track = &runtime.state.library.tracks[0];
        assert_eq!(
            (&track.path, track.title.as_str(), track.track_no),
            (&new, "New", Some(1))
        );
        assert!(error_messages(&event_rx).is_empty());
        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    /// A WAV file of `millis` milliseconds of a quiet tone at `path`.
    fn write_tone_wav(path: &Path, millis: u32) {
        const RATE: u32 = 8_000;
        let samples: Vec<u8> = (0..RATE * millis / 1_000)
            .flat_map(|index| {
                let sample = i16::try_from(index % 64).unwrap_or_default() * 64;
                sample.to_le_bytes()
            })
            .collect();
        let data = u32::try_from(samples.len()).expect("fixture size");
        let mut bytes = Vec::with_capacity(samples.len() + 44);
        bytes.extend_from_slice(b"RIFF");
        bytes.extend_from_slice(&(36 + data).to_le_bytes());
        bytes.extend_from_slice(b"WAVEfmt ");
        bytes.extend_from_slice(&16_u32.to_le_bytes());
        bytes.extend_from_slice(&1_u16.to_le_bytes());
        bytes.extend_from_slice(&1_u16.to_le_bytes());
        bytes.extend_from_slice(&RATE.to_le_bytes());
        bytes.extend_from_slice(&(RATE * 2).to_le_bytes());
        bytes.extend_from_slice(&2_u16.to_le_bytes());
        bytes.extend_from_slice(&16_u16.to_le_bytes());
        bytes.extend_from_slice(b"data");
        bytes.extend_from_slice(&data.to_le_bytes());
        bytes.extend_from_slice(&samples);
        std::fs::write(path, bytes).expect("fixture track");
    }

    /// With the GStreamer engine, a gapless change to the next track and
    /// Repeat One's replay each end a play without a stop: the scrobble
    /// held until the play ends is released at that boundary, and the next
    /// play holds its own, released when playback stops (#988). The
    /// listening is counted on the test's clock; playback is real.
    #[cfg(feature = "gst")]
    #[test]
    fn a_held_scrobble_is_released_at_a_gapless_change_and_at_repeat_one() {
        /// What a tick of the play the test follows did.
        struct Ticked {
            /// The scrobble commands sent.
            sends: Vec<String>,
            path: Option<PathBuf>,
            started_utc: Option<i64>,
            /// Whether the play counts towards a scrobble of its own.
            fresh: bool,
        }
        impl Ticked {
            fn sent(self) -> (Vec<String>, Option<PathBuf>) {
                (self.sends, self.path)
            }
        }
        let _guard = test_guard();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-bridge-held-scrobble-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture dir");
        // Long enough to scrobble: its scrobble point is at 31 s.
        let long = dir.join("long.wav");
        let next = dir.join("next.wav");
        write_tone_wav(&long, 62_000);
        write_tone_wav(&next, 62_000);
        for repeat_one in [false, true] {
            let case = if repeat_one { "Repeat One" } else { "gapless" };
            let (runtime_lastfm, _runtime_commands) = crate::lastfm::test_support::command_handle();
            let mut runtime = BridgeLoopRuntime::new(
                BridgeRuntimeOptions {
                    lastfm: Some((runtime_lastfm, never())),
                    ..BridgeRuntimeOptions::default()
                },
                None,
            );
            cut_off_workers(&mut runtime, &[Worker::Playback]);
            let (analysis_tx, _analysis) = unbounded();
            let (playback, engine_events) =
                crate::playback::PlaybackEngine::on_test_output(analysis_tx);
            runtime.playback = playback;
            // The engine's events reach the loop one per wake.
            let (forward, playback_rx) = unbounded();
            runtime.playback_rx = playback_rx;
            let (event_tx, event_rx) = unbounded();
            let deadline = Instant::now() + Duration::from_secs(20);
            runtime.state.lastfm.enabled = true;
            runtime.state.lastfm.build_configured = true;
            runtime.state.lastfm.auth_state = crate::lastfm::AuthState::Connected;
            runtime
                .state
                .settings
                .integrations
                .lastfm_send_scrobbles_at_play_end = true;
            // The play the test follows, on its own clock.
            let (lastfm, commands) = crate::lastfm::test_support::command_handle();
            let mut tracker = LastFmPlaybackTracker::default();
            let start = Instant::now();
            let mut seconds = 0;
            // Moves the clock on by `advance` seconds and ticks: the
            // scrobble commands sent, and the play followed.
            let mut tick = |runtime: &mut BridgeLoopRuntime, advance: u64| {
                seconds += advance;
                // The tags of whichever track plays.
                runtime.state.metadata.source_path = runtime
                    .state
                    .playback
                    .current
                    .as_ref()
                    .map(|path| path.to_string_lossy().into_owned());
                runtime.state.metadata.artist = "Artist".to_string();
                runtime.state.metadata.title = "Title".to_string();
                super::events::tick_lastfm_playback_at(
                    &runtime.state,
                    &lastfm,
                    &mut tracker,
                    start + Duration::from_secs(seconds),
                    1_700_000_000 + i64::try_from(seconds).expect("small"),
                );
                let sends = commands
                    .try_iter()
                    .filter_map(|command| match command {
                        LastFmCommand::QueueScrobble(entry) => {
                            Some(format!("send {}", entry.timestamp_utc))
                        }
                        LastFmCommand::QueueHeldScrobble(entry) => {
                            Some(format!("hold {}", entry.timestamp_utc))
                        }
                        LastFmCommand::ReleaseScrobble => Some("release".to_string()),
                        _ => None,
                    })
                    .collect::<Vec<_>>();
                Ticked {
                    sends,
                    path: tracker.active_path.clone(),
                    started_utc: tracker.started_at_utc,
                    fresh: tracker.scrobble == PlayScrobble::Counting && !tracker.scrobble_held,
                }
            };
            let wake = |runtime: &mut BridgeLoopRuntime, what: &str| {
                runtime.playback.command(PlaybackCommand::Poll);
                let event = engine_events
                    .recv_deadline(deadline)
                    .unwrap_or_else(|_| panic!("{case}: {what}"));
                forward.send(event).expect("forward the event");
                runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
                while event_rx.try_recv().is_ok() {}
            };
            let command = |runtime: &mut BridgeLoopRuntime, cmd: BridgeCommand| {
                runtime.handle_wake(BridgeLoopWake::Command(cmd), &event_tx);
            };

            if repeat_one {
                command(
                    &mut runtime,
                    BridgeCommand::Playback(BridgePlaybackCommand::SetRepeatMode(RepeatMode::One)),
                );
            }
            command(
                &mut runtime,
                BridgeCommand::Queue(BridgeQueueCommand::Replace {
                    tracks: vec![long.clone(), next.clone()],
                    autoplay: true,
                }),
            );
            while !(runtime.state.playback.current.as_ref() == Some(&long)
                && runtime.state.playback.position_advancing
                && runtime.state.playback.duration >= Duration::from_secs(60))
            {
                wake(&mut runtime, "the long track did not play");
            }
            assert_eq!(
                tick(&mut runtime, 0).sent(),
                (vec![], Some(long.clone())),
                "{case}"
            );
            assert_eq!(
                tick(&mut runtime, 40).sent(),
                (vec!["hold 1700000000".to_string()], Some(long.clone())),
                "{case}"
            );

            // To just before the end, where the engine moves on by itself.
            let generation = runtime.state.last_track_change.generation;
            command(
                &mut runtime,
                BridgeCommand::Playback(BridgePlaybackCommand::Seek(Duration::from_millis(61_000))),
            );
            loop {
                wake(&mut runtime, "the next play did not start");
                assert_ne!(
                    runtime.state.playback.state,
                    PlaybackState::Stopped,
                    "{case}: playback stopped between the plays"
                );
                if runtime.state.last_track_change.generation != generation
                    || runtime.state.playback.current.as_ref() != Some(&long)
                {
                    break;
                }
                // The seek is not the play's end.
                assert_eq!(
                    tick(&mut runtime, 1).sent(),
                    (vec![], Some(long.clone())),
                    "{case}"
                );
            }
            let played = if repeat_one { &long } else { &next };
            assert_eq!(
                runtime.state.playback.current.as_ref(),
                Some(played),
                "{case}"
            );
            // The next play starts with this tick, which releases the last
            // play's scrobble.
            let ticked = tick(&mut runtime, 1);
            assert!(ticked.fresh, "{case}");
            let next_play = ticked.started_utc.expect("the next play started");
            assert_eq!(
                ticked.sent(),
                (vec!["release".to_string()], Some(played.clone())),
                "{case}"
            );

            // The next play holds its own scrobble, by its own start.
            assert_eq!(
                tick(&mut runtime, 40).sent(),
                (vec![format!("hold {next_play}")], Some(played.clone())),
                "{case}"
            );
            command(
                &mut runtime,
                BridgeCommand::Playback(BridgePlaybackCommand::Stop),
            );
            while runtime.state.playback.state != PlaybackState::Stopped {
                wake(&mut runtime, "playback did not stop");
            }
            assert_eq!(
                tick(&mut runtime, 1).sends,
                vec!["release".to_string()],
                "{case}"
            );
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// Starting a row, or a new queue, from Stop and from Pause publishes
    /// the row only as playing: the engine's switch reaches the UI whole,
    /// however the bridge's wakes fall between the engine's events.
    #[test]
    fn a_started_row_is_published_only_as_playing() {
        let _guard = test_guard();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-bridge-start-published-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let files: Vec<PathBuf> = ["a.wav", "b.wav", "c.wav"]
            .iter()
            .map(|name| {
                let path = dir.join(name);
                write_tone_wav(&path, 4_000);
                path
            })
            .collect();
        let starts = [
            (BridgeQueueCommand::PlayAt(1), files[1].clone(), 1),
            (
                BridgeQueueCommand::Replace {
                    tracks: vec![files[2].clone(), files[0].clone()],
                    autoplay: true,
                },
                files[2].clone(),
                0,
            ),
        ];
        for from in [PlaybackState::Stopped, PlaybackState::Paused] {
            for (start, target, row) in &starts {
                let case = format!("{start:?} from {from:?}");
                let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
                let (analysis_tx, _analysis) = unbounded();
                let (playback, engine_events) =
                    crate::playback::PlaybackEngine::on_test_output(analysis_tx);
                runtime.playback = playback;
                // The engine's events reach the loop one per wake.
                let (forward, playback_rx) = unbounded();
                runtime.playback_rx = playback_rx;
                let (event_tx, event_rx) = unbounded();
                let deadline = Instant::now() + Duration::from_secs(20);
                let wake_until =
                    |runtime: &mut BridgeLoopRuntime,
                     what: &str,
                     done: &dyn Fn(&BridgeState) -> bool| {
                        while !done(&runtime.state) {
                            runtime.playback.command(PlaybackCommand::Poll);
                            let event = engine_events
                                .recv_deadline(deadline)
                                .unwrap_or_else(|_| panic!("{case}: {what}"));
                            forward.send(event).expect("forward the event");
                            runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
                        }
                    };
                let command = |runtime: &mut BridgeLoopRuntime, cmd: BridgeCommand| {
                    runtime.handle_wake(BridgeLoopWake::Command(cmd), &event_tx);
                };
                command(
                    &mut runtime,
                    BridgeCommand::Queue(BridgeQueueCommand::Replace {
                        tracks: files[..2].to_vec(),
                        autoplay: false,
                    }),
                );
                wake_until(&mut runtime, "the queue did not open", &|state| {
                    state.playback.current.as_ref() == Some(&files[0])
                });
                if from == PlaybackState::Paused {
                    command(
                        &mut runtime,
                        BridgeCommand::Playback(BridgePlaybackCommand::Play),
                    );
                    wake_until(&mut runtime, "the first row did not play", &|state| {
                        state.playback.state == PlaybackState::Playing
                            && state.playback.position >= Duration::from_millis(200)
                    });
                    command(
                        &mut runtime,
                        BridgeCommand::Playback(BridgePlaybackCommand::Pause),
                    );
                    wake_until(&mut runtime, "the first row did not pause", &|state| {
                        state.playback.state == PlaybackState::Paused
                    });
                }
                runtime.flags.pending_snapshot = SnapshotUrgency::Immediate;
                runtime.maybe_emit_pending_snapshot(&event_tx);
                let before = event_rx
                    .try_iter()
                    .filter_map(|event| match event {
                        BridgeEvent::Snapshot(snapshot) => Some(*snapshot),
                        _ => None,
                    })
                    .last()
                    .expect("a published snapshot");
                let old = (
                    before.playback.current.clone(),
                    before.playback.current_queue_index,
                    before.playback.state,
                    before.play_serial,
                );

                command(&mut runtime, BridgeCommand::Queue(start.clone()));
                wake_until(&mut runtime, "the row did not play", &|state| {
                    state.playback.current.as_ref() == Some(target)
                        && state.playback.state == PlaybackState::Playing
                        && state.playback.position >= Duration::from_millis(300)
                });
                let published: Vec<_> = event_rx
                    .try_iter()
                    .filter_map(|event| match event {
                        BridgeEvent::Snapshot(snapshot) => Some(*snapshot),
                        _ => None,
                    })
                    .collect();
                assert!(!published.is_empty(), "{case}");
                for snapshot in &published {
                    let shown = (
                        snapshot.playback.current.clone(),
                        snapshot.playback.current_queue_index,
                        snapshot.playback.state,
                        snapshot.play_serial,
                    );
                    // The track before, also on no row once a new queue
                    // replaced its own, until the engine switches.
                    if shown == old || shown == (old.0.clone(), None, old.2, old.3) {
                        continue;
                    }
                    assert_eq!(
                        (shown.0.as_ref(), shown.1, shown.2),
                        (Some(target), Some(*row), PlaybackState::Playing),
                        "{case}: the UI saw the switch in part"
                    );
                    assert_ne!(shown.3, old.3, "{case}: a play without its serial");
                }
            }
        }
        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    #[test]
    fn queued_files_are_checked_after_events_and_never_while_idle() {
        use crate::playback::{PlaybackEvent, TrackChangeKind};

        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        // Events reach the loop only from the test.
        let (library_tx, library_rx) = unbounded();
        runtime.library_rx = library_rx;
        let (_playback_tx, playback_rx) = unbounded();
        runtime.playback_rx = playback_rx;
        runtime.edit_refreshes = edit_refresh::EditRefreshWorker::with_refresh(|paths| {
            Ok(crate::library::TrackRefresh {
                indexed: paths
                    .iter()
                    .map(|path| (path.clone(), crate::library::read_track_info(path)))
                    .collect(),
                problem: None,
            })
        });
        let (event_tx, _event_rx) = unbounded();
        let (dir, files) = rename_fixture("idle-validation", &["a.flac", "b.flac"]);
        let checks = |runtime: &BridgeLoopRuntime| runtime.queue_validator.requests;
        let idle = |runtime: &mut BridgeLoopRuntime, event_tx: &Sender<BridgeEvent>| {
            let before = checks(runtime);
            // Saves and snapshots have timers of their own.
            runtime.flags.session_dirty = false;
            runtime.flags.settings_dirty = false;
            runtime.flags.pending_snapshot = SnapshotUrgency::None;
            assert!(
                runtime.next_wake_delay() > Duration::from_secs(60),
                "no timer wakes the loop to check the files"
            );
            for _ in 0..20 {
                runtime.handle_wake(BridgeLoopWake::Tick, event_tx);
            }
            assert_eq!(checks(runtime), before, "nothing is checked while idle");
        };

        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: vec![files[0].clone()],
                autoplay: false,
            })),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 1, "a queue change");
        let result = runtime
            .queue_validator
            .results
            .recv_timeout(Duration::from_secs(10))
            .expect("validation result");
        runtime.handle_wake(BridgeLoopWake::QueueValidated(result), &event_tx);
        idle(&mut runtime, &event_tx);

        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::track_change(
                files[0].clone(),
                0,
                TrackChangeKind::Manual,
                1,
                &runtime.state.playback,
            )),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 2, "a track change");

        let playing = PlaybackSnapshot {
            state: PlaybackState::Playing,
            current: Some(files[0].clone()),
            current_queue_index: Some(0),
            ..runtime.state.playback.clone()
        };
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(playing.clone())),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 3, "playback starting");
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(playing)),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 3, "playback going on");

        library_tx
            .send(LibraryEvent::with_library(LibrarySnapshot {
                tracks: crate::library::shared_tracks(vec![LibraryTrack {
                    path: dir.join("library.flac"),
                    ..LibraryTrack::default()
                }]),
                ..LibrarySnapshot::default()
            }))
            .expect("library snapshot");
        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        assert_eq!(checks(&runtime), 4, "a library change");

        let renamed = dir.join("renamed.flac");
        std::fs::rename(&files[0], &renamed).expect("rename fixture");
        let _ = runtime.apply_renamed_paths(
            1,
            Arc::new(PathRenames::from([(files[0].clone(), renamed.clone())])),
            imports::RenamedDetails::default(),
            crate::library::next_file_sequence(),
            &event_tx,
        );
        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        assert_eq!(checks(&runtime), 5, "a rename");

        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Library(
                BridgeLibraryCommand::RefreshEditedPaths(vec![renamed.clone()]),
            )),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 5, "a tag edit waits for its refresh");
        let refreshed = runtime
            .edit_refreshes
            .results
            .recv_timeout(Duration::from_secs(10))
            .expect("refresh result");
        runtime.handle_wake(BridgeLoopWake::EditsRefreshed(refreshed), &event_tx);
        assert_eq!(checks(&runtime), 6, "a refreshed tag edit");

        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Queue(BridgeQueueCommand::Append(vec![
                files[1].clone(),
            ]))),
            &event_tx,
        );
        assert_eq!(checks(&runtime), 7, "an append");

        let paused = PlaybackSnapshot {
            state: PlaybackState::Paused,
            ..runtime.state.playback.clone()
        };
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(paused.clone())),
            &event_tx,
        );
        for _ in 0..20 {
            runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        }
        assert_eq!(checks(&runtime), 7, "nothing is checked while paused");
        let stopped = PlaybackSnapshot {
            state: PlaybackState::Stopped,
            ..paused
        };
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(stopped)),
            &event_tx,
        );
        idle(&mut runtime, &event_tx);

        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    /// An edit refresh worker that reads titles from `disk`, each read
    /// waiting for one message on `release`.
    struct GatedRefreshes {
        disk: Arc<Mutex<HashMap<PathBuf, String>>>,
        started: Receiver<Vec<PathBuf>>,
        release: Sender<()>,
    }

    fn indexed_titled(title: &str) -> IndexedTrack {
        IndexedTrack {
            search_tags: crate::library::SearchTags::default(),
            title: title.to_string(),
            artist: String::new(),
            album: String::new(),
            cover_path: String::new(),
            cover_stamp: 0,
            cover_read_at: crate::library::CoverReadAt::default(),
            genre: String::new(),
            year: None,
            track_no: None,
            duration_secs: None,
        }
    }

    fn gated_refreshes(runtime: &mut BridgeLoopRuntime) -> GatedRefreshes {
        let disk = Arc::new(Mutex::new(HashMap::<PathBuf, String>::new()));
        let (started_tx, started) = unbounded();
        let (release, release_rx) = unbounded::<()>();
        let files = Arc::clone(&disk);
        runtime.edit_refreshes = edit_refresh::EditRefreshWorker::with_refresh(move |paths| {
            started_tx.send(paths.to_vec()).expect("report the read");
            release_rx
                .recv_timeout(Duration::from_secs(10))
                .expect("release the read");
            let files = files.lock().expect("disk");
            Ok(crate::library::TrackRefresh {
                indexed: paths
                    .iter()
                    .filter_map(|path| Some((path.clone(), indexed_titled(files.get(path)?))))
                    .collect(),
                problem: None,
            })
        });
        GatedRefreshes {
            disk,
            started,
            release,
        }
    }

    impl GatedRefreshes {
        fn set(&self, files: &[(&PathBuf, &str)]) {
            let mut disk = self.disk.lock().expect("disk");
            disk.clear();
            disk.extend(
                files
                    .iter()
                    .map(|(path, title)| ((*path).clone(), title.to_string())),
            );
        }

        fn wait_for_read(&self) -> Vec<PathBuf> {
            self.started
                .recv_timeout(Duration::from_secs(10))
                .expect("a refresh read")
        }
    }

    /// Release reads and apply their results until every request is answered.
    fn finish_edit_refreshes(
        runtime: &mut BridgeLoopRuntime,
        refreshes: &GatedRefreshes,
        event_tx: &Sender<BridgeEvent>,
    ) {
        while !runtime.edit_refreshes.is_idle() {
            refreshes.release.send(()).expect("release a read");
            let result = runtime
                .edit_refreshes
                .results
                .recv_timeout(Duration::from_secs(10))
                .expect("refresh result");
            runtime.handle_wake(BridgeLoopWake::EditsRefreshed(result), event_tx);
        }
    }

    fn library_titles(runtime: &BridgeLoopRuntime) -> HashMap<PathBuf, String> {
        runtime
            .state
            .library
            .tracks
            .iter()
            .map(|track| (track.path.clone(), track.title.clone()))
            .collect()
    }

    /// A runtime whose library holds `tracks` with their titles, and whose
    /// queue holds `queued`, files outside the library with their titles.
    fn stale_refresh_runtime(
        tracks: &[(&PathBuf, &str)],
        queued: &[(&PathBuf, &str)],
    ) -> BridgeLoopRuntime {
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        let (_library_tx, library_rx) = unbounded();
        runtime.library_rx = library_rx;
        let root = p("/music/stale");
        runtime.state.library = Arc::new(LibrarySnapshot {
            roots: vec![LibraryRoot {
                path: root.clone(),
                name: String::new(),
            }],
            tracks: tracks
                .iter()
                .map(|(path, title)| LibraryTrack {
                    path: (*path).clone(),
                    root_path: root.clone(),
                    title: title.to_string(),
                    ..LibraryTrack::default()
                })
                .map(std::sync::Arc::new)
                .collect(),
            ..LibrarySnapshot::default()
        });
        runtime.state.queue = tracks
            .iter()
            .chain(queued)
            .map(|(path, _)| (*path).clone())
            .collect();
        Arc::make_mut(&mut runtime.state.queue_details).extend(
            queued
                .iter()
                .map(|(path, title)| ((*path).clone(), indexed_titled(title))),
        );
        runtime
    }

    /// Rename files on disk through the gate, as the tag editor does, which
    /// reads them at their new names as `disk` then has them. The rename's
    /// notification waits on the import channel.
    fn rename_on_disk(
        runtime: &BridgeLoopRuntime,
        refreshes: &GatedRefreshes,
        renames: &[(&PathBuf, &PathBuf)],
        disk: &[(&PathBuf, &str)],
    ) {
        refreshes.set(disk);
        let renames = renames
            .iter()
            .map(|(old, new)| ((*old).clone(), (*new).clone()))
            .collect::<PathRenames>();
        let details = imports::RenamedDetails {
            indexed: disk
                .iter()
                .map(|(path, title)| ((*path).clone(), indexed_titled(title)))
                .collect(),
            ..imports::RenamedDetails::default()
        };
        runtime
            .imports
            .gate()
            .rename_with_details(|| ((), renames, details));
    }

    /// Have the bridge send a refresh of the files the tag editor saved.
    fn save(
        runtime: &mut BridgeLoopRuntime,
        refreshes: &GatedRefreshes,
        saved: &[&PathBuf],
        event_tx: &Sender<BridgeEvent>,
    ) {
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Library(
                BridgeLibraryCommand::RefreshEditedPaths(
                    saved.iter().map(|path| (*path).clone()).collect(),
                ),
            )),
            event_tx,
        );
        let mut read = refreshes.wait_for_read();
        read.sort();
        let mut expected = saved.iter().map(|path| (*path).clone()).collect::<Vec<_>>();
        expected.sort();
        assert_eq!(read, expected);
    }

    /// Let the refresh read and apply its result.
    fn accept_refresh(
        runtime: &mut BridgeLoopRuntime,
        refreshes: &GatedRefreshes,
        event_tx: &Sender<BridgeEvent>,
    ) {
        refreshes.release.send(()).expect("release the read");
        let result = runtime
            .edit_refreshes
            .results
            .recv_timeout(Duration::from_secs(10))
            .expect("refresh result");
        runtime.handle_wake(BridgeLoopWake::EditsRefreshed(result), event_tx);
    }

    fn queue_titles(runtime: &BridgeLoopRuntime) -> Vec<(PathBuf, String)> {
        runtime
            .state
            .queue
            .iter()
            .map(|path| {
                let title = runtime
                    .state
                    .library_index
                    .position(&runtime.state.library, path)
                    .map(|position| runtime.state.library.tracks[position].title.clone())
                    .or_else(|| {
                        runtime
                            .state
                            .queue_details
                            .get(path)
                            .map(|details| details.title.clone())
                    })
                    .unwrap_or_default();
                (path.clone(), title)
            })
            .collect()
    }

    fn owned(rows: &[(&PathBuf, &str)]) -> Vec<(PathBuf, String)> {
        rows.iter()
            .map(|(path, title)| ((*path).clone(), title.to_string()))
            .collect()
    }

    /// What the bridge handles first, of a rename A→B and a save at B
    /// made after it.
    #[derive(Clone, Copy, Debug)]
    enum ArrivesFirst {
        /// The save's result is applied before the rename's notification.
        SaveResult,
        /// The save is asked for before the rename's notification, and its
        /// result arrives after it.
        SaveRequest,
        Rename,
    }

    fn save_after_rename_shows_the_saved_tags(order: ArrivesFirst) {
        let _guard = test_guard();
        let (a, b) = (p("/music/stale/A/x/a.flac"), p("/music/stale/A/x/b.flac"));
        // A queued file outside the library, renamed and saved with a.
        let (e, f) = (p("/elsewhere/e.flac"), p("/elsewhere/f.flac"));
        let mut runtime = stale_refresh_runtime(&[(&a, "Old")], &[(&e, "Old E")]);
        let (event_tx, event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);

        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&a, &b), (&e, &f)],
            &[(&b, "Renamed"), (&f, "Renamed F")],
        );
        if matches!(order, ArrivesFirst::Rename) {
            apply_next_import_result(&mut runtime, &event_tx);
        }
        refreshes.set(&[(&b, "Saved"), (&f, "Saved F")]);
        save(&mut runtime, &refreshes, &[&b, &f], &event_tx);
        match order {
            ArrivesFirst::SaveResult => {
                accept_refresh(&mut runtime, &refreshes, &event_tx);
                apply_next_import_result(&mut runtime, &event_tx);
            }
            ArrivesFirst::SaveRequest => apply_next_import_result(&mut runtime, &event_tx),
            ArrivesFirst::Rename => {}
        }
        finish_edit_refreshes(&mut runtime, &refreshes, &event_tx);

        assert_eq!(
            queue_titles(&runtime),
            owned(&[(&b, "Saved"), (&f, "Saved F")]),
            "{order:?}"
        );
        assert_eq!(
            library_titles(&runtime),
            HashMap::from([(b, "Saved".to_string())])
        );
        assert!(error_messages(&event_rx).is_empty());
    }

    #[test]
    fn a_save_after_a_rename_applied_before_the_rename_arrives_is_shown() {
        save_after_rename_shows_the_saved_tags(ArrivesFirst::SaveResult);
    }

    #[test]
    fn a_save_after_a_rename_in_flight_when_the_rename_arrives_is_shown() {
        save_after_rename_shows_the_saved_tags(ArrivesFirst::SaveRequest);
    }

    #[test]
    fn a_save_after_a_rename_the_bridge_already_applied_is_shown() {
        save_after_rename_shows_the_saved_tags(ArrivesFirst::Rename);
    }

    #[test]
    fn a_save_between_the_renames_of_a_chain_is_shown() {
        let _guard = test_guard();
        let (a, b, c) = (
            p("/music/stale/A/x/a.flac"),
            p("/music/stale/A/x/b.flac"),
            p("/music/stale/A/x/c.flac"),
        );
        let (e, f, g) = (
            p("/elsewhere/e.flac"),
            p("/elsewhere/f.flac"),
            p("/elsewhere/g.flac"),
        );
        let mut runtime = stale_refresh_runtime(&[(&a, "Old")], &[(&e, "Old E")]);
        let (event_tx, _event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);

        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&a, &b), (&e, &f)],
            &[(&b, "First rename"), (&f, "First rename F")],
        );
        apply_next_import_result(&mut runtime, &event_tx);
        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&b, &c), (&f, &g)],
            &[(&c, "Second rename"), (&g, "Second rename G")],
        );
        // The save at the last names is handled between the two
        // notifications, and its result too.
        refreshes.set(&[(&c, "Saved"), (&g, "Saved G")]);
        save(&mut runtime, &refreshes, &[&c, &g], &event_tx);
        accept_refresh(&mut runtime, &refreshes, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);
        finish_edit_refreshes(&mut runtime, &refreshes, &event_tx);

        assert_eq!(
            queue_titles(&runtime),
            owned(&[(&c, "Saved"), (&g, "Saved G")])
        );
    }

    #[test]
    fn a_save_after_a_swap_is_shown() {
        let _guard = test_guard();
        let (a, b) = (p("/music/stale/A/x/a.flac"), p("/music/stale/A/x/b.flac"));
        let (e, f) = (p("/elsewhere/e.flac"), p("/elsewhere/f.flac"));
        let mut runtime = stale_refresh_runtime(&[(&a, "A"), (&b, "B")], &[(&e, "E"), (&f, "F")]);
        let (event_tx, _event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);

        // Each pair swaps names, and then one file of each is saved.
        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&a, &b), (&b, &a), (&e, &f), (&f, &e)],
            &[(&a, "B"), (&b, "A"), (&e, "F"), (&f, "E")],
        );
        refreshes.set(&[(&a, "B"), (&b, "A, saved"), (&e, "F"), (&f, "E, saved")]);
        save(&mut runtime, &refreshes, &[&b, &f], &event_tx);
        accept_refresh(&mut runtime, &refreshes, &event_tx);
        apply_next_import_result(&mut runtime, &event_tx);
        finish_edit_refreshes(&mut runtime, &refreshes, &event_tx);

        assert_eq!(
            queue_titles(&runtime),
            owned(&[(&b, "A, saved"), (&a, "B"), (&f, "E, saved"), (&e, "F")])
        );
    }

    #[test]
    fn an_edit_refresh_read_before_a_rename_leaves_the_renamed_tracks_alone() {
        let _guard = test_guard();
        let (a, b) = (p("/music/stale/A/x/a.flac"), p("/music/stale/A/x/b.flac"));
        let mut runtime = stale_refresh_runtime(&[(&a, "First"), (&b, "Second")], &[]);
        let (event_tx, _event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);
        refreshes.set(&[(&a, "First, edited"), (&b, "Second")]);

        save(&mut runtime, &refreshes, &[&a], &event_tx);
        refreshes.release.send(()).expect("release the read");
        // The read is done before the files swap names, and its result
        // reaches the bridge after the rename.
        let stale = runtime
            .edit_refreshes
            .results
            .recv_timeout(Duration::from_secs(10))
            .expect("refresh result");
        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&a, &b), (&b, &a)],
            &[(&a, "Second"), (&b, "First, edited")],
        );
        apply_next_import_result(&mut runtime, &event_tx);
        runtime.handle_wake(BridgeLoopWake::EditsRefreshed(stale), &event_tx);
        assert!(runtime.edit_refreshes.is_idle());

        assert_eq!(
            library_titles(&runtime),
            HashMap::from([(a, "Second".to_string()), (b, "First, edited".to_string()),])
        );
    }

    /// A library worker's event with these rows, read after `read_after`.
    fn library_rows_event(
        upserted: &[(&PathBuf, &str)],
        removed: &[&PathBuf],
        read_after: u64,
    ) -> LibraryEvent {
        LibraryEvent {
            changes: crate::library::LibraryChanges {
                roots: None,
                upserted: upserted
                    .iter()
                    .map(|(path, title)| {
                        Arc::new(LibraryTrack {
                            path: (*path).clone(),
                            root_path: p("/music/stale"),
                            title: title.to_string(),
                            ..LibraryTrack::default()
                        })
                    })
                    .collect(),
                removed: removed.iter().map(|path| (*path).clone()).collect(),
                changed_files: Vec::new(),
            },
            status: crate::library::LibraryStatus::default(),
            read_after,
            stopped: false,
        }
    }

    #[test]
    fn a_library_change_read_after_a_rename_stays_when_the_rename_is_applied() {
        let _guard = test_guard();
        let (a, b) = (p("/music/stale/A/x/a.flac"), p("/music/stale/A/x/b.flac"));
        let mut runtime = stale_refresh_runtime(&[(&a, "A"), (&b, "B")], &[]);
        let (event_tx, event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);

        // The files swap names, and the rename's notification waits.
        rename_on_disk(
            &runtime,
            &refreshes,
            &[(&a, &b), (&b, &a)],
            &[(&a, "B"), (&b, "A")],
        );
        // A save of b is read and applied, and its row is kept for the
        // rename.
        refreshes.set(&[(&a, "B"), (&b, "A, saved")]);
        save(&mut runtime, &refreshes, &[&b], &event_tx);
        accept_refresh(&mut runtime, &refreshes, &event_tx);
        assert_eq!(library_titles(&runtime)[&b], "A, saved");
        // A scan reads b again after it changed on disk once more.
        runtime.handle_wake(
            BridgeLoopWake::Library(library_rows_event(
                &[(&b, "A, changed again")],
                &[],
                crate::library::next_file_sequence(),
            )),
            &event_tx,
        );
        assert_eq!(library_titles(&runtime)[&b], "A, changed again");
        assert_eq!(runtime.edit_refreshes.kept_paths(), 1);

        apply_next_import_result(&mut runtime, &event_tx);
        let shown = HashMap::from([
            (a.clone(), "B".to_string()),
            (b.clone(), "A, changed again".to_string()),
        ]);
        assert_eq!(
            library_titles(&runtime),
            shown,
            "once the rename is applied"
        );
        assert_eq!(
            queue_titles(&runtime),
            owned(&[(&b, "A, changed again"), (&a, "B")])
        );
        // The worker reads the rows the rename changed again; the database
        // has the scan's row for b.
        runtime.handle_wake(
            BridgeLoopWake::Library(library_rows_event(
                &[(&a, "B"), (&b, "A, changed again")],
                &[],
                crate::library::next_file_sequence(),
            )),
            &event_tx,
        );
        assert_eq!(
            library_titles(&runtime),
            shown,
            "once the rows are read again"
        );
        // With no rename on its way, nothing is kept for one.
        assert_eq!(runtime.edit_refreshes.kept_paths(), 0);
        assert!(error_messages(&event_rx).is_empty());
    }

    #[test]
    fn a_path_removed_after_a_rename_is_not_restored_when_the_rename_is_applied() {
        let _guard = test_guard();
        let (a, c) = (p("/music/stale/A/x/a.flac"), p("/music/stale/A/x/c.flac"));
        let mut runtime = stale_refresh_runtime(&[(&a, "A")], &[]);
        let (event_tx, event_rx) = unbounded();
        let refreshes = gated_refreshes(&mut runtime);

        rename_on_disk(&runtime, &refreshes, &[(&a, &c)], &[(&c, "A")]);
        refreshes.set(&[(&c, "A, saved")]);
        save(&mut runtime, &refreshes, &[&c], &event_tx);
        accept_refresh(&mut runtime, &refreshes, &event_tx);
        // c is deleted, and a scan finds it gone.
        runtime.handle_wake(
            BridgeLoopWake::Library(library_rows_event(
                &[],
                &[&c],
                crate::library::next_file_sequence(),
            )),
            &event_tx,
        );

        apply_next_import_result(&mut runtime, &event_tx);
        assert_eq!(library_titles(&runtime), HashMap::new());
        assert!(error_messages(&event_rx).is_empty());
    }

    #[test]
    fn renamed_current_track_survives_engine_events() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[Worker::Playback]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let (old_path, new_path) = (p("/music/old name.flac"), p("/music/new name.flac"));
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: vec![old_path.clone(), p("/music/next.flac")],
                autoplay: false,
            }),
            &event_tx,
        );
        let deadline = Instant::now() + Duration::from_secs(5);
        while runtime.state.playback.current.as_ref() != Some(&old_path) {
            assert!(Instant::now() < deadline, "engine reports the loaded track");
            let _ = runtime.drain_pending_updates(&event_tx);
            while event_rx.try_recv().is_ok() {}
            std::thread::sleep(Duration::from_millis(5));
        }

        runtime
            .imports
            .gate()
            .rename(|| ((), PathRenames::from([(old_path, new_path.clone())])));
        apply_next_import_result(&mut runtime, &event_tx);
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            assert_eq!(runtime.state.playback.current.as_ref(), Some(&new_path));
            if runtime.state.unacknowledged_engine_renames.is_empty() {
                break;
            }
            assert!(Instant::now() < deadline, "engine acknowledges the rename");
            let _ = runtime.drain_pending_updates(&event_tx);
            while event_rx.try_recv().is_ok() {}
            std::thread::sleep(Duration::from_millis(5));
        }
        runtime.playback.command(PlaybackCommand::Poll);
        runtime.playback.command(PlaybackCommand::SetVolume(0.5));
        let deadline = Instant::now() + Duration::from_millis(300);
        while Instant::now() < deadline {
            let _ = runtime.drain_pending_updates(&event_tx);
            while event_rx.try_recv().is_ok() {}
            assert_eq!(runtime.state.playback.current.as_ref(), Some(&new_path));
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(runtime.state.queue[0], new_path);
    }

    #[test]
    fn bridge_queue_roundtrip_snapshot_integration() {
        let _guard = test_guard();
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");
        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
            tracks: vec![p("/music/a.flac"), p("/music/b.flac")],
            autoplay: false,
        }));
        bridge.command(BridgeCommand::RequestSnapshot);

        let loaded = wait_for_snapshot_matching(&bridge, Duration::from_secs(10), |s| {
            s.queue_len == 2 && s.selected_queue_index == Some(0)
        })
        .expect("snapshot with loaded queue");
        assert_eq!(loaded.queue_len, 2);
        assert_eq!(loaded.selected_queue_index, Some(0));

        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Clear));
        bridge.command(BridgeCommand::RequestSnapshot);
        let cleared = wait_for_snapshot_matching(&bridge, Duration::from_secs(10), |s| {
            s.queue_len == 0 && s.selected_queue_index.is_none()
        })
        .expect("snapshot with cleared queue");
        assert_eq!(cleared.queue_len, 0);
        assert!(cleared.selected_queue_index.is_none());

        bridge.command(BridgeCommand::Shutdown);
    }

    fn emitted_snapshots(event_rx: &Receiver<BridgeEvent>) -> Vec<BridgeSnapshot> {
        event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Snapshot(snapshot) => Some(*snapshot),
                _ => None,
            })
            .collect()
    }

    fn gapless_change(path: &str, queue_index: usize) -> PlaybackEvent {
        PlaybackEvent::track_change(
            p(path),
            queue_index,
            crate::playback::TrackChangeKind::Gapless,
            2,
            &PlaybackSnapshot {
                state: PlaybackState::Playing,
                ..PlaybackSnapshot::default()
            },
        )
    }

    #[test]
    fn stop_after_current_only_reaches_the_play_the_ui_saw() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, _event_rx) = bounded::<BridgeEvent>(64);
        let (engine_tx, engine_rx) = unbounded();
        runtime.playback = PlaybackEngine::from_command_sender(engine_tx);
        runtime.state.play_serial = 4;
        runtime.state.playback.track_token = 2;
        for play_serial in [3, 4] {
            runtime.handle_wake(
                BridgeLoopWake::Command(BridgeCommand::Playback(
                    BridgePlaybackCommand::SetStopAfterCurrent {
                        play_serial,
                        enabled: true,
                    },
                )),
                &event_tx,
            );
        }
        let requests: Vec<_> = engine_rx
            .try_iter()
            .filter_map(|command| match command {
                PlaybackCommand::SetStopAfterCurrent {
                    track_token,
                    enabled,
                } => Some((track_token, enabled)),
                _ => None,
            })
            .collect();
        assert_eq!(requests, [(2, true)]);
    }

    #[test]
    fn a_volume_set_outside_the_app_is_shown_and_saved_unless_the_app_set_one_since() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let (engine_tx, engine_rx) = unbounded();
        runtime.playback = PlaybackEngine::from_command_sender(engine_tx);
        let set_volume = |runtime: &mut BridgeLoopRuntime, volume: f32| {
            runtime.handle_wake(
                BridgeLoopWake::Command(BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(
                    volume,
                ))),
                &event_tx,
            );
        };
        set_volume(&mut runtime, 0.5);
        let sent = runtime.state.volume_commands_sent;
        assert!(engine_rx
            .try_iter()
            .any(|command| matches!(command, PlaybackCommand::SetVolume(volume) if volume == 0.5)));
        while event_rx.try_recv().is_ok() {}
        runtime.flags.settings_dirty = false;

        // The engine took a volume set elsewhere after the app's last one:
        // the UI and MPRIS show it, and it is saved.
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::OutsideVolume {
                level: 0.66,
                set_volume_commands: sent,
            }),
            &event_tx,
        );
        assert_eq!(runtime.state.settings.volume, 0.66);
        assert!(runtime.flags.settings_dirty);
        let snapshot = emitted_snapshots(&event_rx)
            .pop()
            .expect("a snapshot of the volume set elsewhere");
        assert_eq!(snapshot.settings.volume, 0.66);

        // One the engine took before the app's latest is older than it.
        set_volume(&mut runtime, 0.3);
        runtime.flags.settings_dirty = false;
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::OutsideVolume {
                level: 0.9,
                set_volume_commands: sent,
            }),
            &event_tx,
        );
        assert_eq!(runtime.state.settings.volume, 0.3);
        assert!(!runtime.flags.settings_dirty);

        // The same holds for events that wait as the loop handles another
        // wake.
        let (playback_tx, playback_rx) = unbounded();
        runtime.playback_rx = playback_rx;
        playback_tx
            .send(PlaybackEvent::OutsideVolume {
                level: 0.0,
                set_volume_commands: sent + 1,
            })
            .unwrap();
        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        assert_eq!(runtime.state.settings.volume, 0.0);
        assert!(runtime.flags.settings_dirty);
    }

    #[test]
    fn audio_output_is_restored_and_an_unplug_does_not_replace_the_preference() {
        let _guard = test_guard();
        let dac = AudioDevice::new("usb.2".into(), "USB DAC".into()).unwrap();
        let output = AudioOutput {
            device: Some(dac.clone()),
            pause_on_disconnect: false,
        };
        let (engine_tx, engine_rx) = unbounded();
        let playback = PlaybackEngine::from_command_sender(engine_tx);
        let (analysis, _rx) = AnalysisEngine::new_with_spectrogram_output(None);
        let mut options = BridgeRuntimeOptions {
            settings: Some(BridgeSettings {
                audio_output: output.clone(),
                ..BridgeSettings::default()
            }),
            ..BridgeRuntimeOptions::default()
        };
        let (state, _lastfm, _events) =
            prepare_initial_bridge_state(&mut options, &analysis, &playback);
        assert!(engine_rx.try_iter().any(
            |cmd| matches!(cmd, PlaybackCommand::SetAudioOutput(ref pref) if pref == &output)
        ));
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        runtime.playback = playback;
        runtime.state = state;
        let (tx, rx) = event_channel();
        for devices in [Arc::<[AudioDevice]>::from([dac]), Arc::default()] {
            runtime.handle_wake(
                BridgeLoopWake::Playback(PlaybackEvent::AudioDevices(devices.clone())),
                &tx,
            );
            let snapshot = emitted_snapshots(&rx).pop().unwrap();
            assert_eq!(snapshot.audio_devices, devices);
            assert_eq!(snapshot.settings.audio_output, output);
        }
        runtime.flags.settings_dirty = false;
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Settings(
                BridgeSettingsCommand::SetAudioOutput(AudioOutput::default()),
            )),
            &tx,
        );
        assert!(runtime.flags.settings_dirty);
        assert!(engine_rx.try_iter().any(|cmd| matches!(cmd, PlaybackCommand::SetAudioOutput(pref) if pref == AudioOutput::default())));
    }

    #[test]
    fn replay_gain_settings_reach_the_engine_at_start_and_when_changed_and_are_saved() {
        use crate::playback::{ReplayGainMode, ReplayGainSettings};

        let _guard = test_guard();
        let saved = ReplayGainSettings {
            mode: ReplayGainMode::Album,
            preamp_db: 2.0,
            untagged_db: -3.5,
        };
        let (engine_tx, engine_rx) = unbounded();
        let playback = PlaybackEngine::from_command_sender(engine_tx);
        let (analysis, _analysis_rx) = AnalysisEngine::new_with_spectrogram_output(None);
        let mut options = BridgeRuntimeOptions {
            settings: Some(BridgeSettings {
                replay_gain: saved,
                ..BridgeSettings::default()
            }),
            ..BridgeRuntimeOptions::default()
        };
        let (state, _lastfm, _lastfm_rx) =
            prepare_initial_bridge_state(&mut options, &analysis, &playback);
        assert_eq!(state.settings.replay_gain, saved);
        assert!(engine_rx.try_iter().any(
            |command| matches!(command, PlaybackCommand::SetReplayGain(settings) if settings == saved)
        ));

        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let (engine_tx, engine_rx) = unbounded();
        runtime.playback = PlaybackEngine::from_command_sender(engine_tx);
        runtime.flags.settings_dirty = false;
        let track = ReplayGainSettings {
            mode: ReplayGainMode::Track,
            preamp_db: 20.0,
            untagged_db: 1.5,
        };
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Settings(
                BridgeSettingsCommand::SetReplayGain(track),
            )),
            &event_tx,
        );
        let clamped = ReplayGainSettings {
            preamp_db: 15.0,
            ..track
        };
        assert_eq!(runtime.state.settings.replay_gain, clamped);
        assert!(runtime.flags.settings_dirty);
        assert!(engine_rx.try_iter().any(
            |command| matches!(command, PlaybackCommand::SetReplayGain(settings) if settings == clamped)
        ));
        let snapshot = emitted_snapshots(&event_rx)
            .pop()
            .expect("a snapshot of the new settings");
        assert_eq!(snapshot.settings.replay_gain, clamped);

        runtime.flags.settings_dirty = false;
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Settings(
                BridgeSettingsCommand::SetShowReplayGainInStatusBar(false),
            )),
            &event_tx,
        );
        assert!(!runtime.state.settings.show_replay_gain_in_status_bar);
        assert!(runtime.flags.settings_dirty);
        // Only the UI acts on it.
        assert!(engine_rx.try_iter().next().is_none());
    }

    #[test]
    fn a_gapless_track_change_keeps_a_queue_edit_in_the_snapshot() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let (playback_tx, playback_rx) = unbounded();
        runtime.playback_rx = playback_rx;
        // The UI has the queue the bridge started with.
        runtime.state.queue = vec![p("/music/a.flac"), p("/music/b.flac")];
        runtime.state.queue_sync.request_full();
        assert!(runtime.emit_snapshot(&event_tx));
        while event_rx.try_recv().is_ok() {}

        // On its own, a gapless change moves only the playing index, which
        // the playback section carries.
        runtime.handle_wake(
            BridgeLoopWake::Playback(gapless_change("/music/a.flac", 0)),
            &event_tx,
        );
        let snapshots = emitted_snapshots(&event_rx);
        assert!(!snapshots.is_empty());
        assert!(snapshots
            .iter()
            .all(|snapshot| snapshot.queue_update.is_none()));

        // The engine's next gapless change is waiting when the loop takes a
        // queue edit, and the loop handles both before it sends a snapshot.
        playback_tx
            .send(gapless_change("/music/b.flac", 1))
            .expect("queue the track change");
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::Queue(BridgeQueueCommand::Append(vec![p(
                "/music/edit.flac",
            )]))),
            &event_tx,
        );
        assert_eq!(runtime.state.playback.current_queue_index, Some(1));
        let snapshot = emitted_snapshots(&event_rx)
            .pop()
            .expect("a snapshot after the edit");
        let Some(QueueUpdate::Edits { edits, .. }) = snapshot.queue_update else {
            panic!("the edit, not the whole queue: {:?}", snapshot.queue_update);
        };
        assert_eq!(
            edits,
            vec![QueueEdit::Insert {
                at: 2,
                paths: vec![p("/music/edit.flac")]
            }]
        );
        assert_eq!(snapshot.playback.current_queue_index, Some(1));
        assert!(!runtime.state.queue_sync.has_pending());
    }

    #[test]
    fn queue_files_whose_tags_could_not_be_read_are_logged_counted_per_batch() {
        use std::os::unix::ffi::OsStrExt;

        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        let dir = crate::paths::test_root().join("queue-detail-failures");
        std::fs::create_dir_all(&dir).expect("fixture folder");
        // Distinct native paths with the same lossy display name.
        let paths =
            [b"\xfe.ac3", b"\xff.ac3"].map(|name| dir.join(std::ffi::OsStr::from_bytes(name)));
        for path in &paths {
            std::fs::write(path, [0u8; 128]).expect("fixture");
            // Stands in for a tag reader that panics on the file.
            crate::library::panic_on_read(path);
        }
        let queue = [paths.clone(), paths.clone()].concat();
        runtime.state.queue.clone_from(&queue);
        runtime.state.queue_detail_generation += 1;

        runtime.queue_validator.request(&runtime.state);
        let result = runtime
            .queue_validator
            .results
            .recv_timeout(Duration::from_secs(5))
            .expect("validation result");
        runtime.handle_wake(BridgeLoopWake::QueueValidated(result), &event_tx);

        assert_eq!(runtime.state.queue, queue);
        for path in &paths {
            assert_eq!(crate::library::reads_of(path), 1);
        }
        // The queue shows the file names, so Recent Issues is not told.
        let errors: Vec<BridgeError> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error),
                _ => None,
            })
            .collect();
        assert!(errors.is_empty(), "{errors:?}");
        // The diagnostics log is, once for the batch.
        let logged = test_log::lines_containing(
            "[ferrous] [playback] warning: Could not read the tags of 2 files in the queue",
        );
        assert_eq!(logged.len(), 1, "{logged:?}");
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn an_error_is_logged_by_the_bridge_only_when_it_cannot_reach_the_ui() {
        let delivered = BridgeError::error(ErrorCategory::Settings, "delivered save failure")
            .about("/fixture/settings.toml");
        let (event_tx, event_rx) = event_channel();
        assert!(send_error(&event_tx, delivered.clone()));
        assert!(matches!(event_rx.try_recv(), Ok(BridgeEvent::Error(error)) if error == delivered));
        // `BridgeClient::reportError` logs it as it shows it.
        assert!(test_log::lines_containing("delivered save failure").is_empty());

        drop(event_rx);
        let undelivered = BridgeError::warning(ErrorCategory::Settings, "undelivered save failure")
            .about("/fixture/settings.toml");
        assert!(!send_error(&event_tx, undelivered));
        assert_eq!(
            test_log::lines_containing("undelivered save failure"),
            vec![
                "[ferrous] [settings] warning: undelivered save failure (/fixture/settings.toml)"
                    .to_string()
            ]
        );
    }

    #[test]
    fn errors_and_save_answers_reach_a_relay_that_is_behind() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        // The relay falls behind: snapshots fill its backlog, and the bridge
        // holds back the next one.
        while runtime.emit_snapshot(&event_tx) {}
        assert_eq!(event_rx.len(), MAX_RELAY_BACKLOG);

        runtime.handle_wake(
            BridgeLoopWake::Analysis(AnalysisEvent::WorkerFailed("worker failed".to_string())),
            &event_tx,
        );
        runtime.handle_wake(
            BridgeLoopWake::Command(BridgeCommand::SaveState(7)),
            &event_tx,
        );

        let events: Vec<BridgeEvent> = event_rx.try_iter().collect();
        assert_eq!(events.len(), MAX_RELAY_BACKLOG + 2);
        assert!(events[..MAX_RELAY_BACKLOG]
            .iter()
            .all(|event| matches!(event, BridgeEvent::Snapshot(_))));
        assert!(matches!(
            &events[MAX_RELAY_BACKLOG],
            BridgeEvent::Error(error) if error.message == "worker failed"
                && error.category == ErrorCategory::Analysis
        ));
        assert!(matches!(
            events[MAX_RELAY_BACKLOG + 1],
            BridgeEvent::StateSaved {
                request_id: 7,
                result: Ok(())
            }
        ));
        // With the backlog gone, snapshots go again.
        assert!(runtime.emit_snapshot(&event_tx));
    }

    #[test]
    fn metadata_event_emits_snapshot_immediately_while_stopped() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        let track = p("/tmp/ferrous_reactive_stopped_metadata.flac");
        runtime.state.playback.current = Some(track.clone());
        runtime.state.playback.state = PlaybackState::Stopped;

        runtime.handle_wake(
            BridgeLoopWake::Metadata(MetadataEvent::Loaded(Box::new(TrackMetadata {
                source_path: Some(track.to_string_lossy().to_string()),
                title: "ferrous_reactive_stopped_metadata".to_string(),
                ..TrackMetadata::default()
            }))),
            &event_tx,
        );

        let snapshot = match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::Snapshot(snapshot)) => *snapshot,
            other => panic!("expected immediate snapshot, got {other:?}"),
        };
        assert_eq!(snapshot.playback.state, PlaybackState::Stopped);
        assert_eq!(snapshot.playback.current.as_ref(), Some(&track));
        assert_eq!(snapshot.metadata.title, "ferrous_reactive_stopped_metadata");
    }

    #[test]
    fn clearing_the_queue_keeps_the_running_decodes_overview_away() {
        // The engine clears its track; the overview decode of the track
        // goes on and keeps reporting under its token (#671).
        let _guard = test_guard();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-cleared-overview-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |elapsed| elapsed.as_nanos())
        ));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let track = dir.join("01.wav");
        crate::metadata::write_numbered_test_wave(&track, 1, 1);
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[Worker::Playback]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(64);
        let (analysis_tx, analysis_rx) = crossbeam_channel::unbounded::<AnalysisEvent>();
        runtime.analysis_rx = analysis_rx;
        let pump_until =
            |runtime: &mut BridgeLoopRuntime, what: &str, done: &dyn Fn(&BridgeState) -> bool| {
                let deadline = Instant::now() + Duration::from_secs(10);
                while !done(&runtime.state) {
                    assert!(Instant::now() < deadline, "{what}");
                    let _ = runtime.drain_pending_updates(&event_tx);
                    while event_rx.try_recv().is_ok() {}
                    std::thread::sleep(Duration::from_millis(5));
                }
            };
        runtime.handle_command(
            BridgeCommand::Queue(BridgeQueueCommand::Replace {
                tracks: vec![track.clone()],
                autoplay: false,
            }),
            &event_tx,
        );
        pump_until(&mut runtime, "the engine loads the track", &|state| {
            state.playback.current.as_ref() == Some(&track) && state.analysis_track_token != 0
        });
        let token = runtime.state.analysis_track_token;
        let progress = |seconds: f32, complete: bool| {
            AnalysisEvent::Snapshot(AnalysisSnapshot {
                waveform_peaks: vec![0.5; 8],
                waveform_coverage_seconds: seconds,
                waveform_complete: complete,
                sample_rate_hz: 44_100,
                track_token: token,
                ..AnalysisSnapshot::default()
            })
        };
        analysis_tx
            .send(progress(60.0, false))
            .expect("queue the snapshot");
        pump_until(&mut runtime, "the overview shows", &|state| {
            !state.analysis.waveform_peaks.is_empty()
        });

        runtime.handle_command(BridgeCommand::Queue(BridgeQueueCommand::Clear), &event_tx);
        pump_until(&mut runtime, "the engine clears its track", &|state| {
            state.playback.current.is_none() && state.analysis.waveform_peaks.is_empty()
        });
        analysis_tx
            .send(progress(600.0, true))
            .expect("queue the snapshot");
        let _ = runtime.drain_pending_updates(&event_tx);
        assert!(analysis_tx.is_empty(), "the bridge took the snapshot");
        assert!(runtime.state.analysis.waveform_peaks.is_empty());
        assert!(!runtime.state.analysis.waveform_complete);
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// Clearing the queue while a track plays, is paused, or after a stop
    /// ends the track's analysis: its session sends no more columns, and the
    /// next track queued and played is analysed as usual, in either display
    /// mode (#962).
    #[test]
    fn clearing_the_queue_ends_the_unloaded_tracks_analysis() {
        #[derive(Debug, Clone, Copy)]
        enum Clear {
            WhilePlaying,
            WhilePaused,
            AfterStop,
        }
        let _guard = test_guard();
        let dir = std::env::temp_dir().join(format!(
            "ferrous-cleared-analysis-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |elapsed| elapsed.as_nanos())
        ));
        std::fs::create_dir(&dir).expect("fixture dir");
        let cleared = dir.join("cleared.wav");
        let next = dir.join("next.wav");
        write_tone_wav(&cleared, 60_000);
        write_tone_wav(&next, 4_000);
        for mode in [
            SpectrogramDisplayMode::Rolling,
            SpectrogramDisplayMode::Centered,
        ] {
            for clear in [Clear::WhilePlaying, Clear::WhilePaused, Clear::AfterStop] {
                let case = format!("{clear:?} in {mode:?}");
                let (spectral_tx, spectral_rx) = unbounded();
                let generation = Arc::new(AtomicU64::new(0));
                let route = SpectrogramOutputRoute {
                    sender: spectral_tx,
                    generation: Arc::clone(&generation),
                    stops: Arc::default(),
                };
                let mut runtime =
                    BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), Some(route));
                // The test reads the analysis thread's snapshots itself.
                let analysis_events = std::mem::replace(&mut runtime.analysis_rx, never());
                cut_off_workers(&mut runtime, &[Worker::Playback]);
                let (playback, engine_events) =
                    PlaybackEngine::on_test_output(runtime.analysis.sender());
                runtime.playback = playback;
                let (forward, playback_rx) = unbounded();
                runtime.playback_rx = playback_rx;
                runtime.state.settings.spectrogram_display_mode = mode;
                runtime
                    .analysis
                    .command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
                let (event_tx, event_rx) = unbounded();
                let deadline = Instant::now() + Duration::from_secs(20);
                let wake_until =
                    |runtime: &mut BridgeLoopRuntime,
                     what: &str,
                     done: &dyn Fn(&BridgeState) -> bool| {
                        while !done(&runtime.state) {
                            runtime.playback.command(PlaybackCommand::Poll);
                            let event = engine_events
                                .recv_deadline(deadline)
                                .unwrap_or_else(|_| panic!("{case}: {what}"));
                            forward.send(event).expect("forward the event");
                            runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
                            while event_rx.try_recv().is_ok() {}
                        }
                    };
                let command = |runtime: &mut BridgeLoopRuntime, cmd: BridgeCommand| {
                    runtime.handle_wake(BridgeLoopWake::Command(cmd), &event_tx);
                };
                let next_chunk = || match spectral_rx.recv_deadline(deadline) {
                    Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => chunk,
                    other => panic!("{case}: expected a spectral chunk, got {other:?}"),
                };

                command(
                    &mut runtime,
                    BridgeCommand::Queue(BridgeQueueCommand::Replace {
                        tracks: vec![cleared.clone()],
                        autoplay: true,
                    }),
                );
                wake_until(&mut runtime, "the track did not play", &|state| {
                    state.playback.current.as_ref() == Some(&cleared)
                        && state.playback.state == PlaybackState::Playing
                        && state.playback.position >= Duration::from_millis(200)
                        && state.analysis_track_token != 0
                });
                let token = runtime.state.analysis_track_token;
                while next_chunk().track_token != token {}
                match clear {
                    Clear::WhilePlaying => {}
                    Clear::WhilePaused => {
                        command(
                            &mut runtime,
                            BridgeCommand::Playback(BridgePlaybackCommand::Pause),
                        );
                        wake_until(&mut runtime, "the track did not pause", &|state| {
                            state.playback.state == PlaybackState::Paused
                        });
                    }
                    Clear::AfterStop => {
                        command(
                            &mut runtime,
                            BridgeCommand::Playback(BridgePlaybackCommand::Stop),
                        );
                        wake_until(&mut runtime, "the track did not stop", &|state| {
                            state.playback.state == PlaybackState::Stopped
                        });
                    }
                }

                command(
                    &mut runtime,
                    BridgeCommand::Queue(BridgeQueueCommand::Clear),
                );
                wake_until(&mut runtime, "the queue did not clear", &|state| {
                    state.playback.current.is_none() && state.analysis_track_token == 0
                });
                // The analysis thread takes its commands in order: once it
                // has taken this one, it has taken the clear's.
                runtime
                    .analysis
                    .command(AnalysisCommand::SetSampleRate(12_345));
                let analysed = loop {
                    match analysis_events.recv_deadline(deadline) {
                        Ok(AnalysisEvent::Snapshot(snapshot))
                            if snapshot.sample_rate_hz == 12_345 =>
                        {
                            break snapshot.track_token;
                        }
                        Ok(_) => {}
                        Err(error) => panic!("{case}: no analysis snapshot: {error}"),
                    }
                };
                assert_eq!(analysed, 0, "{case}: the cleared track is still analysed");
                // Every session of the cleared track is older than this.
                let ended = generation.load(Ordering::Relaxed);

                command(
                    &mut runtime,
                    BridgeCommand::Queue(BridgeQueueCommand::Replace {
                        tracks: vec![next.clone()],
                        autoplay: true,
                    }),
                );
                wake_until(&mut runtime, "the next track did not play", &|state| {
                    state.playback.current.as_ref() == Some(&next)
                        && state.playback.state == PlaybackState::Playing
                        && state.analysis_track_token != 0
                });
                let next_token = runtime.state.analysis_track_token;
                assert!(next_token > token, "{case}");
                let first = loop {
                    let chunk = next_chunk();
                    if chunk.track_token == next_token {
                        break chunk;
                    }
                    assert!(
                        chunk.track_token == token && chunk.generation < ended,
                        "{case}: a column of token {} generation {} after the clear (ended at {ended})",
                        chunk.track_token,
                        chunk.generation,
                    );
                };
                assert!(first.generation > ended, "{case}");
                assert!(first.buffer_reset, "{case}");
            }
        }
        std::fs::remove_dir_all(dir).expect("remove fixture");
    }

    #[test]
    fn analysis_worker_failures_reach_the_ui_as_errors() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        let (analysis_tx, analysis_rx) = crossbeam_channel::unbounded::<AnalysisEvent>();
        runtime.analysis_rx = analysis_rx;

        // One failure wakes the loop; the next is found by the drain path.
        analysis_tx
            .send(AnalysisEvent::WorkerFailed("drained".to_string()))
            .expect("queue drained failure");
        runtime.handle_wake(
            BridgeLoopWake::Analysis(AnalysisEvent::WorkerFailed("woken".to_string())),
            &event_tx,
        );

        let errors: Vec<String> = event_rx
            .try_iter()
            .filter_map(|event| match event {
                BridgeEvent::Error(error) => Some(error.message),
                _ => None,
            })
            .collect();
        assert_eq!(errors, ["woken", "drained"]);
    }

    #[test]
    fn analysis_wake_forwards_following_precomputed_chunks_from_drain_path() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);

        let (analysis_tx, analysis_rx) = crossbeam_channel::unbounded::<AnalysisEvent>();
        runtime.analysis_rx = analysis_rx;

        let first = crate::analysis::PrecomputedSpectrogramChunk {
            pair: None,
            track_token: 7,
            generation: 11,
            columns_u8: vec![1, 2],
            bins_per_column: 1,
            column_count: 2,
            channel_count: 1,
            start_column_index: 0,
            total_columns_estimate: 4,
            sample_rate_hz: 44_100,
            hop_size: 1_024,
            fft_size: 0,
            coverage_seconds: 0.05,
            complete: false,
            buffer_reset: false,
            clear_history: false,
            column_placement: crate::analysis::ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        };
        let second = crate::analysis::PrecomputedSpectrogramChunk {
            pair: None,
            track_token: 7,
            generation: 11,
            columns_u8: vec![3, 4],
            bins_per_column: 1,
            column_count: 2,
            channel_count: 1,
            start_column_index: 2,
            total_columns_estimate: 4,
            sample_rate_hz: 44_100,
            hop_size: 1_024,
            fft_size: 0,
            coverage_seconds: 0.10,
            complete: false,
            buffer_reset: false,
            clear_history: false,
            column_placement: crate::analysis::ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        };

        analysis_tx
            .send(AnalysisEvent::PrecomputedSpectrogramChunk(second.clone()))
            .expect("queue follow-up precomputed chunk");

        runtime.handle_wake(
            BridgeLoopWake::Analysis(AnalysisEvent::PrecomputedSpectrogramChunk(first.clone())),
            &event_tx,
        );

        match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::PrecomputedSpectrogramChunk(chunk)) => {
                assert_eq!(chunk.start_column_index, first.start_column_index);
                assert_eq!(chunk.column_count, first.column_count);
                assert_eq!(chunk.columns_u8, first.columns_u8);
            }
            other => panic!("expected first precomputed chunk, got {other:?}"),
        }

        match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::PrecomputedSpectrogramChunk(chunk)) => {
                assert_eq!(chunk.start_column_index, second.start_column_index);
                assert_eq!(chunk.column_count, second.column_count);
                assert_eq!(chunk.columns_u8, second.columns_u8);
            }
            other => panic!("expected drained precomputed chunk, got {other:?}"),
        }

        assert!(event_rx.try_recv().is_err());
    }

    #[test]
    fn library_event_publishes_tree_after_worker_completion() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);

        let root = p("/music");
        let snapshot = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(vec![library_track(
                "/music/Artist/Album/01 - Song.flac",
                &root,
                "Artist",
                "Album",
                Some(2020),
                Some(1),
            )]),
            ..LibrarySnapshot::default()
        };

        runtime.handle_wake(
            BridgeLoopWake::Library(LibraryEvent::with_library(snapshot)),
            &event_tx,
        );

        let result = loop {
            let result = runtime
                .tree_worker
                .results
                .recv_timeout(Duration::from_secs(2))
                .expect("tree worker result");
            if runtime.tree_worker.is_current(&result) {
                break result;
            }
        };
        while event_rx.try_recv().is_ok() {}
        runtime.handle_wake(BridgeLoopWake::Tree(result), &event_tx);

        let snapshot = match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::Snapshot(snapshot)) => *snapshot,
            other => panic!("expected library snapshot, got {other:?}"),
        };
        let paths: Vec<&Path> = snapshot
            .library
            .tracks
            .iter()
            .map(|track| track.path.as_path())
            .collect();
        assert_eq!(paths, [p("/music/Artist/Album/01 - Song.flac")]);
        assert!(snapshot.pre_built_tree_bytes.is_some());
        assert!(!snapshot
            .pre_built_tree_bytes
            .as_ref()
            .is_some_and(|bytes| bytes.is_empty()));
    }

    #[test]
    fn playing_position_updates_wait_for_coarse_heartbeat() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        let track = p("/tmp/ferrous_playing_heartbeat.flac");
        runtime.state.playback.current = Some(track.clone());
        runtime.state.playback.state = PlaybackState::Playing;
        runtime.last_playing_poll = Instant::now();
        runtime.last_snapshot_emit = Instant::now();

        let mut playback_snapshot = runtime.state.playback.clone();
        playback_snapshot.position = Duration::from_secs(1);
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(playback_snapshot)),
            &event_tx,
        );

        assert!(event_rx.recv_timeout(Duration::from_millis(20)).is_err());
        assert_eq!(runtime.state.playback.state, PlaybackState::Playing);
        assert_eq!(runtime.state.playback.current.as_ref(), Some(&track));
        assert_eq!(runtime.state.playback.position, Duration::from_secs(1));

        runtime.last_snapshot_emit = Instant::now()
            .checked_sub(runtime.playing_snapshot_interval)
            .unwrap_or_else(Instant::now);
        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);

        match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::Snapshot(_)) => {}
            other => panic!("expected heartbeat snapshot, got {other:?}"),
        }
    }

    #[test]
    fn paused_or_stopped_playback_sets_no_timer_on_the_bridge() {
        let _guard = test_guard();
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = bounded::<BridgeEvent>(32);
        runtime.state.playback.current = Some(p("/tmp/ferrous_idle_bridge.flac"));
        // Saves and snapshots have timers of their own.
        runtime.flags.session_dirty = false;
        runtime.flags.settings_dirty = false;

        runtime.state.playback.state = PlaybackState::Playing;
        assert!(runtime.next_wake_delay() <= runtime.playing_poll_interval);
        for state in [PlaybackState::Paused, PlaybackState::Stopped] {
            runtime.state.playback.state = state;
            assert_eq!(runtime.next_playback_poll_delay(), None, "{state:?}");
            assert!(
                runtime.next_wake_delay() > Duration::from_secs(60),
                "a timer wakes the {state:?} bridge"
            );
        }

        // A paused position change still reaches the UI, at the paused
        // heartbeat's pace.
        runtime.state.playback.state = PlaybackState::Paused;
        let mut moved = runtime.state.playback.clone();
        moved.position = Duration::from_secs(3);
        runtime.handle_wake(
            BridgeLoopWake::Playback(PlaybackEvent::Snapshot(moved)),
            &event_tx,
        );
        assert_eq!(runtime.flags.pending_snapshot, SnapshotUrgency::Heartbeat);
        assert!(runtime.next_wake_delay() <= runtime.paused_snapshot_interval);
        runtime.last_snapshot_emit = Instant::now()
            .checked_sub(runtime.paused_snapshot_interval)
            .unwrap_or_else(Instant::now);
        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        match event_rx.recv_timeout(Duration::from_millis(20)) {
            Ok(BridgeEvent::Snapshot(snapshot)) => {
                assert_eq!(snapshot.playback.position, Duration::from_secs(3));
            }
            other => panic!("expected a paused snapshot, got {other:?}"),
        }
        runtime.flags.session_dirty = false;
        assert!(runtime.next_wake_delay() > Duration::from_secs(60));
    }

    /// The first snapshot that matches `predicate`. It asks the bridge for
    /// snapshots until one does, since the heartbeat snapshots omit the
    /// queue.
    #[cfg(not(feature = "gst"))]
    fn poll_for_snapshot(
        bridge: &FrontendBridgeHandle,
        what: &str,
        predicate: impl Fn(&BridgeSnapshot) -> bool,
    ) -> BridgeSnapshot {
        let deadline = Instant::now() + Duration::from_secs(10);
        while Instant::now() < deadline {
            bridge.command(BridgeCommand::RequestSnapshot);
            if let Some(snapshot) =
                wait_for_snapshot_matching(bridge, Duration::from_millis(200), &predicate)
            {
                return snapshot;
            }
        }
        panic!("no snapshot: {what}");
    }

    /// A queue played from its last row, a seek past that track's end,
    /// which ends it and with it the queue, and the removal of its row.
    #[cfg(not(feature = "gst"))]
    #[test]
    fn bridge_queue_play_seek_past_the_end_and_remove_integration() {
        let _guard = test_guard();
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");
        let first = p("/music/a.flac");
        let second = p("/music/b.flac");
        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
            tracks: vec![first.clone(), second.clone()],
            autoplay: false,
        }));
        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::PlayAt(1)));
        poll_for_snapshot(&bridge, "the last track plays", |s| {
            s.playback.current.as_ref() == Some(&second)
                && s.playback.state == crate::playback::PlaybackState::Playing
        });
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::Seek(
            Duration::from_secs(500),
        )));
        // The seek goes to the end of the last track, which stops there
        // and keeps the track.
        let ended = poll_for_snapshot(&bridge, "the last track ended after the seek", |s| {
            s.queue_len == 2
                && s.selected_queue_index == Some(1)
                && s.playback.current.as_ref() == Some(&second)
                && s.playback.state == crate::playback::PlaybackState::Stopped
        });
        assert_eq!(ended.playback.current_queue_index, Some(1));
        assert_eq!(ended.playback.position, Duration::ZERO);

        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Remove(1)));
        let removed = poll_for_snapshot(&bridge, "snapshot after removing selected track", |s| {
            s.queue_len == 1
                && s.selected_queue_index == Some(0)
                && s.playback.current.as_ref() != Some(&second)
        });
        assert_eq!(removed.playback.current.as_ref(), Some(&first));
        assert_eq!(removed.selected_queue_index, Some(0));

        bridge.command(BridgeCommand::Shutdown);
    }

    /// Seeks the decoder rejects never reach playback, and the largest it
    /// takes goes to the end of the track, as a seek past its end does.
    #[cfg(not(feature = "gst"))]
    #[test]
    fn bridge_survives_seeks_beyond_any_track() {
        let _guard = test_guard();
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");
        let first = p("/music/seek_range_a.flac");
        let second = p("/music/seek_range_b.flac");
        let decode_seek = |seconds: f64| {
            let mut command = 7_u16.to_le_bytes().to_vec();
            command.extend_from_slice(&8_u32.to_le_bytes());
            command.extend_from_slice(&seconds.to_le_bytes());
            ffi::parse_binary_command(&command)
        };
        let playing = |track: &PathBuf| {
            let track = track.clone();
            move |s: &BridgeSnapshot| {
                s.playback.current.as_ref() == Some(&track)
                    && s.playback.state == crate::playback::PlaybackState::Playing
            }
        };

        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
            tracks: vec![first.clone(), second.clone()],
            autoplay: true,
        }));
        poll_for_snapshot(&bridge, "first track playing", playing(&first));

        for seconds in [
            -1.0,
            f64::NAN,
            f64::INFINITY,
            f64::NEG_INFINITY,
            1e30,
            f64::MAX,
        ] {
            assert!(decode_seek(seconds).is_err(), "seek to {seconds} decoded");
        }
        // Nothing was sent, so the first track plays on from its start.
        let unchanged = poll_for_snapshot(&bridge, "first track still playing", playing(&first));
        assert!(unchanged.playback.position < Duration::from_secs(60));

        let Ok(Some(seek)) = decode_seek(18_446_744_073_709_549_568.0) else {
            panic!("the largest seek was not decoded");
        };
        bridge.command(seek);
        let handed_off = poll_for_snapshot(&bridge, "second track playing", playing(&second));
        assert_eq!(handed_off.playback.current_queue_index, Some(1));

        bridge.command(BridgeCommand::Shutdown);
    }

    #[cfg(not(feature = "gst"))]
    #[test]
    fn bridge_reports_each_play_of_a_repeated_or_duplicated_file() {
        let _guard = test_guard();
        let bridge = FrontendBridgeHandle::spawn().expect("spawn bridge");
        let track = p("/tmp/ferrous_repeat_case.flac");
        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
            tracks: vec![track.clone(), track.clone()],
            autoplay: true,
        }));
        let first = poll_for_snapshot(&bridge, "first play", |s| {
            s.queue_len == 2
                && s.playback.current.as_ref() == Some(&track)
                && s.playback.state == crate::playback::PlaybackState::Playing
        });
        assert_eq!(first.playback.current_queue_index, Some(0));

        bridge.command(BridgeCommand::Playback(
            BridgePlaybackCommand::SetRepeatMode(RepeatMode::One),
        ));
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::Seek(
            Duration::from_secs(180),
        )));
        let replay = poll_for_snapshot(&bridge, "replay", |s| {
            s.playback.track_token > first.playback.track_token
        });
        assert_eq!(replay.playback.current_queue_index, Some(0));
        assert_eq!(replay.playback.current.as_ref(), Some(&track));

        bridge.command(BridgeCommand::Playback(
            BridgePlaybackCommand::SetRepeatMode(RepeatMode::Off),
        ));
        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::Seek(
            Duration::from_secs(180),
        )));
        let second_row = poll_for_snapshot(&bridge, "second row", |s| {
            s.playback.track_token > replay.playback.track_token
        });
        assert_eq!(second_row.playback.current_queue_index, Some(1));
        assert_eq!(second_row.playback.current.as_ref(), Some(&track));

        bridge.command(BridgeCommand::Shutdown);
    }

    /// A natural handoff makes the next track current and keeps playing,
    /// and the snapshots keep the old metadata until the new arrives.
    #[cfg(not(feature = "gst"))]
    #[test]
    fn bridge_natural_handoff_keeps_old_metadata_until_new_metadata_arrives() {
        let _guard = test_guard();
        let first = p("/tmp/ferrous_metadata_case_a.flac");
        let second = p("/tmp/ferrous_metadata_case_b.flac");
        // The second track's metadata is read only once the test has seen
        // the handoff, so the handoff's snapshot has the old metadata.
        let (release_second_read, second_read_released) = crossbeam_channel::bounded::<()>(0);
        let gated = second.clone();
        let bridge = FrontendBridgeHandle::spawn_with_options(BridgeRuntimeOptions {
            metadata_read_hook: Some(Box::new(move |path: &Path| {
                if path == gated {
                    // Released when the test drops its end.
                    let _ = second_read_released.recv();
                }
            })),
            ..BridgeRuntimeOptions::default()
        })
        .expect("spawn bridge");
        // The metadata tells which track it is of by its source, since the
        // tracks have no tags to read.
        let first_source = first.to_string_lossy().into_owned();
        let second_source = second.to_string_lossy().into_owned();

        bridge.command(BridgeCommand::Queue(BridgeQueueCommand::Replace {
            tracks: vec![first.clone(), second.clone()],
            autoplay: true,
        }));
        let first_loaded = poll_for_snapshot(&bridge, "first track + metadata loaded", |s| {
            s.queue_len == 2
                && s.playback.current.as_ref() == Some(&first)
                && s.playback.state == crate::playback::PlaybackState::Playing
                && s.metadata.source_path.as_ref() == Some(&first_source)
        });
        assert_eq!(
            first_loaded.metadata.source_path,
            Some(first_source.clone())
        );

        bridge.command(BridgeCommand::Playback(BridgePlaybackCommand::Seek(
            Duration::from_secs(180),
        )));
        let handoff_snapshot = poll_for_snapshot(
            &bridge,
            "handoff snapshot keeps old metadata before new metadata arrives",
            |s| {
                s.queue_len == 2
                    && s.playback.current.as_ref() == Some(&second)
                    && s.playback.state == crate::playback::PlaybackState::Playing
                    && s.metadata.source_path.as_ref() == Some(&first_source)
            },
        );
        assert_eq!(handoff_snapshot.playback.current.as_ref(), Some(&second));
        assert_eq!(handoff_snapshot.metadata.source_path, Some(first_source));

        drop(release_second_read);
        let updated_metadata =
            poll_for_snapshot(&bridge, "metadata updated for handed-off track", |s| {
                s.queue_len == 2
                    && s.playback.current.as_ref() == Some(&second)
                    && s.metadata.source_path.as_ref() == Some(&second_source)
            });
        assert_eq!(updated_metadata.metadata.source_path, Some(second_source));

        bridge.command(BridgeCommand::Shutdown);
    }

    /// A runtime with a library database of its own, whose engine commands
    /// the test reads, and a library folder with one artist's album.
    struct LibraryOrderFixture {
        runtime: BridgeLoopRuntime,
        /// The library worker's events, which the test hands to the runtime
        /// one at a time; the runtime's own receiver gets none.
        library_rx: Receiver<LibraryEvent>,
        event_tx: Sender<BridgeEvent>,
        _event_rx: Receiver<BridgeEvent>,
        _engine_rx: Receiver<PlaybackCommand>,
        folder: PathBuf,
        root: PathBuf,
        album: PathBuf,
    }

    impl LibraryOrderFixture {
        fn new(name: &str, tracks: &[&str]) -> Self {
            static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
            let folder = crate::paths::test_root().join(format!(
                "bridge-library-order-{name}-{}",
                NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ));
            let album = folder.join("music/Artist/Album");
            std::fs::create_dir_all(&album).expect("album folder");
            let root = folder.join("music").canonicalize().expect("canonical root");
            let album = root.join("Artist/Album");
            let mut runtime = BridgeLoopRuntime::new(
                BridgeRuntimeOptions {
                    library_db: Some(folder.join("library.sqlite3")),
                    ..BridgeRuntimeOptions::default()
                },
                None,
            );
            let (engine_tx, engine_rx) = unbounded();
            runtime.playback = PlaybackEngine::from_command_sender(engine_tx);
            let library_rx = std::mem::replace(&mut runtime.library_rx, never());
            let (event_tx, event_rx) = unbounded();
            let mut fixture = Self {
                runtime,
                library_rx,
                event_tx,
                _event_rx: event_rx,
                _engine_rx: engine_rx,
                folder,
                root,
                album,
            };
            for track in tracks {
                fixture.write(track);
            }
            fixture.command(BridgeLibraryCommand::AddRoot {
                path: fixture.root.clone(),
                name: String::new(),
            });
            fixture.wait_for_tracks(tracks.len());
            fixture
        }

        fn write(&self, track: &str) {
            std::fs::write(self.album.join(track), track.as_bytes()).expect("track file");
        }

        fn command(&mut self, command: BridgeLibraryCommand) {
            let event_tx = self.event_tx.clone();
            self.runtime.handle_wake(
                BridgeLoopWake::Command(BridgeCommand::Library(command)),
                &event_tx,
            );
        }

        /// Applies the library worker's events until the bridge has `count`
        /// tracks and no scan runs.
        fn wait_for_tracks(&mut self, count: usize) {
            let deadline = Instant::now() + Duration::from_secs(20);
            while self.runtime.state.library.tracks.len() != count
                || self.runtime.state.library_status.scan_in_progress
            {
                let event = self
                    .library_rx
                    .recv_deadline(deadline)
                    .expect("the library reaches the expected tracks");
                self.apply(event);
            }
        }

        /// Applies the library worker's events until a scan has started and
        /// finished, and returns the paths that the scan's events upserted
        /// or removed. Each event is seen, so the scan's status is too.
        fn wait_for_scan(&mut self) -> Vec<PathBuf> {
            let deadline = Instant::now() + Duration::from_secs(20);
            let mut started = false;
            let mut changed = Vec::new();
            loop {
                let event = self
                    .library_rx
                    .recv_deadline(deadline)
                    .expect("the scan finishes");
                let scanning = event.status.scan_in_progress;
                started |= scanning;
                if started {
                    changed.extend(
                        event
                            .changes
                            .upserted
                            .iter()
                            .map(|track| track.path.clone()),
                    );
                    changed.extend(event.changes.removed.iter().cloned());
                }
                self.apply(event);
                if started && !scanning {
                    return changed;
                }
            }
        }

        fn apply(&mut self, event: LibraryEvent) {
            let event_tx = self.event_tx.clone();
            self.runtime
                .handle_wake(BridgeLoopWake::Library(event), &event_tx);
        }

        /// The queue after `command` appends to an empty queue.
        fn queued_by(&mut self, command: BridgeLibraryCommand) -> Vec<String> {
            self.runtime.state.queue.clear();
            self.command(command);
            let deadline = Instant::now() + Duration::from_secs(10);
            let event_tx = self.event_tx.clone();
            while self.runtime.state.queue.is_empty() {
                if let Ok(result) = self.runtime.imports.results.recv_deadline(deadline) {
                    self.runtime
                        .handle_wake(BridgeLoopWake::Import(result), &event_tx);
                } else {
                    panic!("nothing was queued");
                }
            }
            self.runtime
                .state
                .queue
                .iter()
                .map(|path| {
                    path.file_name()
                        .expect("name")
                        .to_string_lossy()
                        .into_owned()
                })
                .collect()
        }

        fn album_key(&self) -> BridgeLibraryCommand {
            let root = self.root.to_string_lossy();
            BridgeLibraryCommand::AppendAlbumByKey {
                artist: format!("artist|{root}|Artist"),
                album: format!("album|{root}|Artist|Album"),
            }
        }
    }

    impl Drop for LibraryOrderFixture {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.folder);
        }
    }

    #[test]
    fn the_library_watches_its_roots_as_the_setting_says() {
        let _guard = test_guard();
        let folder = crate::paths::test_root().join("bridge-library-watching");
        let _ = std::fs::remove_dir_all(&folder);
        std::fs::create_dir_all(folder.join("music")).expect("library folder");
        let root = folder.join("music").canonicalize().expect("canonical root");
        std::fs::write(root.join("a.mp3"), b"a").expect("track");
        let mut runtime = BridgeLoopRuntime::new(
            BridgeRuntimeOptions {
                library_db: Some(folder.join("library.sqlite3")),
                library_watching: true,
                ..BridgeRuntimeOptions::default()
            },
            None,
        );
        assert!(runtime.state.settings.library_watch_enabled);
        let (event_tx, _event_rx) = unbounded();
        let run = |runtime: &mut BridgeLoopRuntime, command| {
            runtime.handle_wake(BridgeLoopWake::Command(command), &event_tx);
        };
        let wait_for = |runtime: &mut BridgeLoopRuntime, count: usize| {
            let (event_tx, _event_rx) = unbounded();
            let deadline = Instant::now() + Duration::from_secs(20);
            while runtime.state.library.tracks.len() != count
                || runtime.state.library_status.scan_in_progress
            {
                let event = runtime
                    .library_rx
                    .recv_deadline(deadline)
                    .unwrap_or_else(|_| panic!("the library reaches {count} tracks"));
                runtime.handle_wake(BridgeLoopWake::Library(event), &event_tx);
            }
        };
        run(
            &mut runtime,
            BridgeCommand::Library(BridgeLibraryCommand::AddRoot {
                path: root.clone(),
                name: String::new(),
            }),
        );
        wait_for(&mut runtime, 1);

        // Seen by the watcher: no rescan was asked for.
        std::fs::write(root.join("b.mp3"), b"b").expect("track");
        wait_for(&mut runtime, 2);

        run(
            &mut runtime,
            BridgeCommand::Settings(BridgeSettingsCommand::SetLibraryWatchEnabled(false)),
        );
        assert!(!runtime.state.settings.library_watch_enabled);
        assert!(runtime.flags.settings_dirty);
        std::fs::write(root.join("c.mp3"), b"c").expect("track");
        // Turning watching on rescans the roots.
        run(
            &mut runtime,
            BridgeCommand::Settings(BridgeSettingsCommand::SetLibraryWatchEnabled(true)),
        );
        wait_for(&mut runtime, 3);
        drop(runtime);
        let _ = std::fs::remove_dir_all(&folder);
    }

    #[test]
    fn a_track_added_by_a_rescan_is_queued_in_its_album_place() {
        let _guard = test_guard();
        let mut fixture = LibraryOrderFixture::new("rescan", &["02.mp3", "03.mp3"]);
        fixture.write("01.mp3");
        fixture.command(BridgeLibraryCommand::RescanRoot(fixture.root.clone()));
        fixture.wait_for_tracks(3);

        let expected = ["01.mp3", "02.mp3", "03.mp3"];
        let album = fixture.album_key();
        assert_eq!(fixture.queued_by(album), expected);
        assert_eq!(
            fixture.queued_by(BridgeLibraryCommand::AppendArtistByKey {
                artist: format!("artist|{}|Artist", fixture.root.to_string_lossy()),
            }),
            expected
        );
        assert_eq!(
            fixture.queued_by(BridgeLibraryCommand::AppendRootByPath {
                root: fixture.root.to_string_lossy().into_owned(),
            }),
            expected
        );
        assert_eq!(
            fixture.queued_by(BridgeLibraryCommand::AppendAllTracks),
            expected
        );
        // The bridge's tracks are in the order a full read of the database has.
        let mut read = LibrarySnapshot::default();
        crate::library::schema_load_snapshot_for_test(
            &fixture.folder.join("library.sqlite3"),
            &mut read,
        );
        let paths = |library: &LibrarySnapshot| {
            library
                .tracks
                .iter()
                .map(|track| track.path.clone())
                .collect::<Vec<_>>()
        };
        assert_eq!(paths(&fixture.runtime.state.library), paths(&read));
    }

    #[test]
    fn an_album_is_queued_in_the_order_the_tree_shows_it() {
        let _guard = test_guard();
        // Unnumbered files: the tree orders them by collated path, and the
        // database by bytes, which put "Zebra" first.
        let fixture_tracks = ["Zebra.mp3", "Éclair.mp3", "élan 10.mp3", "élan 9.mp3"];
        let mut fixture = LibraryOrderFixture::new("collated", &fixture_tracks);
        let expected = ["Éclair.mp3", "élan 9.mp3", "élan 10.mp3", "Zebra.mp3"];
        let album = fixture.album_key();
        assert_eq!(fixture.queued_by(album), expected);
        let root = fixture.root.to_string_lossy().into_owned();
        assert_eq!(
            fixture.queued_by(BridgeLibraryCommand::AppendAlbumByKey {
                artist: "Artist".to_string(),
                album: "Album".to_string(),
            }),
            expected
        );
        for command in [
            BridgeLibraryCommand::AppendArtistByKey {
                artist: format!("artist|{root}|Artist"),
            },
            BridgeLibraryCommand::AppendRootByPath { root },
            BridgeLibraryCommand::AppendAllTracks,
        ] {
            assert_eq!(fixture.queued_by(command), expected);
        }
        // The bridge keeps the database's order.
        assert_eq!(
            fixture
                .runtime
                .state
                .library
                .tracks
                .iter()
                .map(|track| track
                    .path
                    .file_name()
                    .expect("name")
                    .to_string_lossy()
                    .into_owned())
                .collect::<Vec<_>>(),
            ["Zebra.mp3", "Éclair.mp3", "élan 10.mp3", "élan 9.mp3"]
        );
    }

    #[test]
    fn a_renamed_track_is_queued_in_its_new_place() {
        let _guard = test_guard();
        let mut fixture = LibraryOrderFixture::new("rename", &["01.mp3", "02.mp3", "03.mp3"]);
        // A rename on disk and in the database, as the tag editor's.
        let old = fixture.album.join("03.mp3");
        let new = fixture.album.join("00.mp3");
        std::fs::rename(&old, &new).expect("rename the file");
        rusqlite::Connection::open(fixture.folder.join("library.sqlite3"))
            .and_then(|conn| {
                conn.execute(
                    "UPDATE tracks SET path = ?2 WHERE path = ?1",
                    rusqlite::params![old.to_string_lossy(), new.to_string_lossy()],
                )
            })
            .expect("rename the row");
        let event_tx = fixture.event_tx.clone();
        let _ = fixture.runtime.apply_renamed_paths(
            1,
            Arc::new(PathRenames::from([(old.clone(), new.clone())])),
            imports::RenamedDetails::default(),
            crate::library::next_file_sequence(),
            &event_tx,
        );

        let album = fixture.album_key();
        assert_eq!(fixture.queued_by(album), ["00.mp3", "01.mp3", "02.mp3"]);
        // The rows the rename changed are read again, and the renamed file
        // changed since, so the rescan reads it too; the order stays.
        crate::tag_write::write_test_mp3_with_only_id3v1(
            &new,
            &[
                (lofty::tag::ItemKey::TrackTitle, "Zero"),
                (lofty::tag::ItemKey::TrackArtist, "Artist"),
                (lofty::tag::ItemKey::AlbumTitle, "Album"),
            ],
        );
        fixture.command(BridgeLibraryCommand::RescanRoot(fixture.root.clone()));
        assert!(fixture.wait_for_scan().contains(&new));
        let position = fixture
            .runtime
            .state
            .library_index
            .position(&fixture.runtime.state.library, &new)
            .expect("the renamed track");
        assert_eq!(fixture.runtime.state.library.tracks[position].title, "Zero");
        let album = fixture.album_key();
        assert_eq!(fixture.queued_by(album), ["00.mp3", "01.mp3", "02.mp3"]);
    }

    #[test]
    fn a_rescan_that_reaches_a_root_after_a_rename_keeps_what_it_read_there() {
        let _guard = test_guard();
        let mut fixture = LibraryOrderFixture::new("rescan-all-rename", &["01.mp3"]);
        // A second root, which a rescan of all roots reads after the first.
        let next = fixture.folder.join("next");
        std::fs::create_dir_all(&next).expect("second root");
        let next = next.canonicalize().expect("canonical root");
        let [a, b, c, d] = ["a", "b", "c", "d"].map(|name| next.join(format!("{name}.flac")));
        for (path, title) in [(&a, "A"), (&b, "B"), (&c, "C")] {
            crate::tag_write::write_test_flac(path, &[("TITLE", title)]);
        }
        fixture.command(BridgeLibraryCommand::AddRoot {
            path: next.clone(),
            name: String::new(),
        });
        fixture.wait_for_tracks(4);
        let refreshes = gated_refreshes(&mut fixture.runtime);
        let event_tx = fixture.event_tx.clone();

        // The rescan waits in the first root.
        let first = fixture.album.join("01.mp3");
        std::fs::write(&first, b"01.mp3, changed").expect("change the first root");
        let (started, release) = crate::library::hold_read(&first);
        fixture.command(BridgeLibraryCommand::RescanAll);
        started
            .recv_timeout(Duration::from_secs(20))
            .expect("the rescan reads the first root");

        // Meanwhile a and b swap names and c becomes d, as the tag editor
        // renames them: on disk, in the database, and through the gate,
        // whose notification waits.
        let moved = next.join("moved.flac");
        for (from, to) in [(&a, &moved), (&b, &a), (&moved, &b), (&c, &d)] {
            std::fs::rename(from, to).expect("rename the file");
            rusqlite::Connection::open(fixture.folder.join("library.sqlite3"))
                .and_then(|conn| {
                    conn.execute(
                        "UPDATE tracks SET path = ?2 WHERE path = ?1",
                        rusqlite::params![from.to_string_lossy(), to.to_string_lossy()],
                    )
                })
                .expect("rename the row");
        }
        rename_on_disk(
            &fixture.runtime,
            &refreshes,
            &[(&a, &b), (&b, &a), (&c, &d)],
            &[(&a, "B"), (&b, "A"), (&d, "C")],
        );
        // Saves of b and d are read and applied, and kept for the rename.
        refreshes.set(&[(&b, "A, saved"), (&d, "C, saved")]);
        save(&mut fixture.runtime, &refreshes, &[&b, &d], &event_tx);
        accept_refresh(&mut fixture.runtime, &refreshes, &event_tx);
        // Then b changes again and d is deleted, before the rescan reaches
        // the second root.
        crate::tag_write::write_test_flac(&b, &[("TITLE", "A, changed again")]);
        std::fs::remove_file(&d).expect("delete d");
        drop(release);
        let scanned = fixture.wait_for_scan();
        assert!(
            scanned.contains(&b) && scanned.contains(&d),
            "the rescan read b and found d gone: {scanned:?}"
        );

        // What the rescan read in the second root is newer than the rename
        // and the saves: b keeps the rescan's row, and d stays gone.
        apply_next_import_result(&mut fixture.runtime, &event_tx);
        let titles = library_titles(&fixture.runtime);
        let titles: HashMap<&Path, &str> = titles
            .iter()
            .filter(|(path, _)| path.starts_with(&next))
            .map(|(path, title)| (path.as_path(), title.as_str()))
            .collect();
        assert_eq!(
            titles,
            HashMap::from([(a.as_path(), "B"), (b.as_path(), "A, changed again")])
        );
    }

    /// A runtime whose library holds the track of `album` through the
    /// link, by the artist "Artist".
    fn runtime_with_linked_album(
        album: &library_alias::test_support::LinkedAlbum,
    ) -> (
        BridgeLoopRuntime,
        Sender<BridgeEvent>,
        Receiver<BridgeEvent>,
    ) {
        let mut runtime = BridgeLoopRuntime::new(BridgeRuntimeOptions::default(), None);
        // The library is the test's own. The library worker reads the
        // database the tests share, and its reports would replace that
        // library while the alias worker answers for it.
        cut_off_workers(&mut runtime, &[]);
        let (event_tx, event_rx) = event_channel();
        runtime.state.library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&album.root)],
            tracks: crate::library::shared_tracks(vec![library_track(
                &album.linked.to_string_lossy(),
                &album.root,
                "Artist",
                "Album",
                None,
                Some(1),
            )]),
            ..LibrarySnapshot::default()
        });
        (runtime, event_tx, event_rx)
    }

    /// Wait for the alias worker's answer, and hand it to the loop.
    fn apply_alias_answer(runtime: &mut BridgeLoopRuntime, event_tx: &Sender<BridgeEvent>) {
        let result = runtime
            .alias_worker
            .results
            .recv_timeout(Duration::from_secs(5))
            .expect("alias answer");
        runtime.handle_wake(BridgeLoopWake::LibraryAlias(result), event_tx);
    }

    #[test]
    fn the_playing_track_is_found_in_the_library_through_a_link() {
        let _guard = test_guard();
        let album = library_alias::test_support::linked_album();
        let (mut runtime, event_tx, _event_rx) = runtime_with_linked_album(&album);
        // Opened from outside the library, the file is queued by its
        // canonical path.
        runtime.state.metadata.source_path = Some(album.canonical.to_string_lossy().into_owned());
        assert!(runtime
            .state
            .snapshot(false)
            .now_playing_tree_keys
            .is_empty());

        runtime.handle_wake(BridgeLoopWake::Tick, &event_tx);
        apply_alias_answer(&mut runtime, &event_tx);

        let snapshot = runtime.state.snapshot(false);
        assert_eq!(
            snapshot.now_playing_library_path,
            album.linked.to_string_lossy()
        );
        let root = album.root.to_string_lossy();
        assert_eq!(
            snapshot.now_playing_tree_keys,
            [format!("root|{root}"), format!("artist|{root}|Album"),]
        );

        // The library as the track is spelled in it needs no worker.
        runtime.state.metadata.source_path = Some(album.linked.to_string_lossy().into_owned());
        assert!(runtime.state.paths_to_find_in_library().is_empty());
        assert_eq!(
            runtime.state.snapshot(false).now_playing_library_path,
            album.linked.to_string_lossy()
        );
    }

    #[test]
    fn show_in_library_finds_a_track_through_a_link_and_says_when_it_cannot() {
        let _guard = test_guard();
        let album = library_alias::test_support::linked_album();
        let (mut runtime, event_tx, event_rx) = runtime_with_linked_album(&album);
        let show = |path: &Path| {
            BridgeLoopWake::Command(BridgeCommand::Library(
                BridgeLibraryCommand::ShowTrackInLibrary(path.to_path_buf()),
            ))
        };

        runtime.handle_wake(show(&album.canonical), &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 0);
        apply_alias_answer(&mut runtime, &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 1);
        assert_eq!(
            runtime.state.library_view_selection_key,
            format!("track|{}", album.linked.to_string_lossy())
        );
        assert!(error_messages(&event_rx).is_empty());
        // The tree it asks for keeps the rows it opened.
        let artist = format!("artist|{}|Album", album.root.to_string_lossy());
        assert!(runtime.state.expanded_keys.contains(&artist));
        loop {
            let tree = runtime
                .tree_worker
                .results
                .recv_timeout(Duration::from_secs(5))
                .expect("tree");
            let current = runtime.tree_worker.is_current(&tree);
            runtime.handle_wake(BridgeLoopWake::Tree(tree), &event_tx);
            if current {
                break;
            }
        }
        assert!(
            runtime.state.expanded_keys.contains(&artist),
            "{:?}",
            runtime.state.expanded_keys
        );

        // In a changed library, an answer found before is not shown: the
        // link may lead elsewhere now. The worker answers again first.
        runtime.state.library = Arc::new((*runtime.state.library).clone());
        runtime.handle_wake(show(&album.canonical), &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 1);
        apply_alias_answer(&mut runtime, &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 2);

        // A track the library holds as asked is shown at once.
        runtime.handle_wake(show(&album.linked), &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 3);

        // A file the library does not have is reported, not ignored.
        let outside = album.base.join("elsewhere/Album/missing.flac");
        runtime.handle_wake(show(&outside), &event_tx);
        apply_alias_answer(&mut runtime, &event_tx);
        assert_eq!(runtime.state.library_reveal_generation, 3);
        assert_eq!(
            error_messages(&event_rx),
            ["This file is not in the library."]
        );
        assert!(runtime.state.pending_reveal.is_none());
    }
}
