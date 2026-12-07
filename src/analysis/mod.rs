// SPDX-License-Identifier: GPL-3.0-or-later

mod cache;
mod centered_view;
mod channel_layout;
mod column_hop;
pub(crate) use channel_layout::probe_source_channel_labels;
mod decoders;
mod fft;
pub(crate) mod format_probe;
mod frequency_cap;
mod output;
mod quantize;
pub(crate) mod retention;
use output::{resets_spectral_stream, AnalysisEventOutput, AnalysisOutputs};
#[cfg(feature = "gst")]
mod gst_lifecycle;
#[cfg(feature = "gst")]
mod gst_waveform;
mod session;
mod stft_batch;
pub(crate) mod stream_end;
#[cfg(test)]
mod test_flac;
mod track_io;
mod waveform_prefill;
mod waveform_pyramid;
mod waveform_service;
mod waveform_window;

pub(crate) use waveform_service::{release_reader, release_unread, retain_reader, WaveformReader};
pub(crate) use waveform_window::{decode_waveform_window_cancellable, WaveformWindow};

use std::cell::Cell;
use std::fs::File;
use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering},
    Arc,
};
use std::time::{Duration, Instant};

use crossbeam_channel::{unbounded, Receiver, Sender, TryRecvError};
use symphonia::core::audio::SampleBuffer;

use cache::{usize_to_u64, WaveformSourceStamp};
use centered_view::CenteredView;
use decoders::{packet_first_frame, probe_audio, symphonia_track_shape};
use fft::{ensure_sample_buffer, CutOff, OverviewProgress, WaveformAccumulator, MIN_PREVIEW_PEAKS};
#[cfg(feature = "gst")]
use gst_waveform::decode_waveform_peaks_stream_gst;
use session::{
    spawn_centered_staging_worker, spawn_spectrogram_decode_worker, PublishedTrackLength,
    SessionHandoff, SessionReport, SpectrogramWorkerCommand, SpectrogramWorkerHandles,
    SpectrogramWorkerStatus,
};
use symphonia::core::codecs::{CodecType, DecoderOptions};
use symphonia::core::errors::Error as SymphoniaError;
use symphonia::core::io::MediaSource;
use track_io::{
    format_from_name, spawn_track_io, stamp_of, FormatCache, TrackFormat, TrackIoReply,
    TrackIoRequest,
};
use waveform_prefill::PrefillSlot;

use crate::playback::{remap_path, PathRenames};
use crate::profile_logging::heartbeat_trace_enabled;
#[cfg(feature = "gst")]
use crate::raw_audio::is_raw_surround_file;
#[cfg(feature = "gst")]
use crate::raw_audio::same_surround_extension;
use crate::worker_thread::JoinableThread;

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

/// An update of the overview waveform decode of the active track.
#[derive(Debug, Clone)]
pub struct WaveformUpdate {
    peaks: Vec<f32>,
    coverage_seconds: f32,
    /// Whether the decode reached the end of the file.
    complete: bool,
    /// Whether this is the decode's last update.
    done: bool,
    /// Whether the decode found the file cut off at `coverage_seconds`.
    ends_early: Option<CutOff>,
    /// The stamp of the file the decode read, which may be another than the
    /// one at the path when the track was loaded; `None` if not known, and
    /// then the waveform is not saved.
    source: Option<WaveformSourceStamp>,
}

impl WaveformUpdate {
    /// The update of an overview decode of the file of stamp `source`.
    fn of(
        peaks: Vec<f32>,
        coverage_seconds: f32,
        progress: OverviewProgress,
        source: Option<WaveformSourceStamp>,
    ) -> Self {
        Self {
            peaks,
            coverage_seconds,
            complete: progress == OverviewProgress::Complete,
            done: progress != OverviewProgress::Partial,
            ends_early: match progress {
                OverviewProgress::EndsEarly(cut) => Some(cut),
                _ => None,
            },
            source,
        }
    }
}

/// Logs that the overview decode of the file at `path` stopped at an error
/// after `coverage_seconds`, once for each play: the waveform shows only
/// the audio before it. A file cut off is shown to the user instead; see
/// [`AnalysisEvent::FileEndsEarly`].
fn log_truncated_overview(path: Option<&Path>, coverage_seconds: f32) {
    let file = path.map_or_else(
        || "the track".to_string(),
        crate::frontend_bridge::quoted_path,
    );
    crate::frontend_bridge::log_info(
        crate::frontend_bridge::ErrorCategory::Analysis,
        &format!(
            "The waveform decode of {file} stopped at a read error after {coverage_seconds:.1} s; \
             the waveform shows the audio before it."
        ),
    );
}

/// Logs that the overview decode of the file at `path` ended with no audio,
/// once for each play: the waveform stays empty.
fn log_empty_overview(path: Option<&Path>) {
    let file = path.map_or_else(
        || "the track".to_string(),
        crate::frontend_bridge::quoted_path,
    );
    crate::frontend_bridge::log_info(
        crate::frontend_bridge::ErrorCategory::Analysis,
        &format!(
            "The waveform decode of {file} found no audio it could read; the waveform stays empty."
        ),
    );
}

#[derive(Debug, Clone)]
pub enum AnalysisCommand {
    SetTrack {
        path: PathBuf,
        reset_spectrogram: bool,
        track_token: u64,
        /// Preserve continuous spectrogram history on compatible gapless transitions.
        gapless: bool,
    },
    ResetSpectrogram,
    SetSampleRate(u32),
    SetFftSize(usize),
    /// Whether sessions send only the bins up to their rate family's
    /// frequency cap (see `frequency_cap`). A change restarts the session.
    SetSpectrogramFrequencyCap(bool),
    SetSpectrogramZoomLevel(f32),
    SetSpectrogramWidgetWidth(u32),
    SetSpectrogramActive(bool),
    SetSpectrogramViewMode(SpectrogramViewMode),
    SetSpectrogramDisplayMode(SpectrogramDisplayMode),
    RestartCurrentTrack {
        position_seconds: f64,
        clear_history: bool,
    },
    PositionUpdate(f64),
    SeekPosition(f64),
    /// The centered spectrogram of `track_token` stays where the user moved
    /// it, centred on `center_seconds` of the track, rather than following
    /// the playhead; `None` follows the playhead again. Sessions decode the
    /// view and its lookahead wherever it is. An anchor for another track
    /// than the active one is stale and ignored, as is one in rolling mode.
    SetSpectrogramViewAnchor {
        track_token: u64,
        center_seconds: Option<f64>,
    },
    WaveformProgress {
        track_token: u64,
        update: WaveformUpdate,
    },
    /// Prepare staged spectrogram data for a likely gapless successor.
    /// Sent from about-to-finish (~2 s before track end, same-format only).
    /// The analysis runtime checks format compatibility and spawns an
    /// off-screen staging thread if the candidate matches the active session.
    PrepareGaplessContinuation {
        path: PathBuf,
    },
    /// Cancel any in-progress staged continuation and restart the
    /// spectrogram session.  Used when the current track stays playing
    /// but the gapless prediction is invalid (seek near EOF, queue
    /// mutation).  The restart recovers from possible wrong-file decode.
    CancelStagedContinuation,
    /// Clear any in-progress staged continuation without restarting.
    /// Used when a `SetTrack` or stop follows immediately, superseding
    /// the worker session via generation or stopping playback.
    ClearStagedContinuation,
    /// Files were renamed on disk: each old path maps to its new one. The
    /// audio is the same, so the analysis shown stays, and later decodes
    /// open the files at their new paths. The whole map applies at once, so
    /// a swap moves each path once.
    RemapPaths(Arc<PathRenames>),
    /// Stop the analysis threads. Only the engine sends this, when it is
    /// dropped; commands sent after it are ignored.
    Shutdown,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum SpectrogramViewMode {
    #[default]
    Downmix,
    PerChannel,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum SpectrogramDisplayMode {
    #[default]
    Rolling,
    Centered,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum SpectrogramChannelLabel {
    #[default]
    Mono,
    FrontLeft,
    FrontRight,
    FrontCenter,
    Lfe,
    SideLeft,
    SideRight,
    RearLeft,
    RearRight,
    RearCenter,
    Unknown,
}

#[derive(Debug, Clone, Default)]
pub struct AnalysisSpectrogramChannel {
    pub label: SpectrogramChannelLabel,
    pub rows: Vec<Vec<f32>>,
}

#[derive(Debug, Clone, Default)]
pub struct AnalysisSnapshot {
    pub waveform_peaks: Vec<f32>,
    pub waveform_coverage_seconds: f32,
    /// Whether the overview is whole: no more of it comes. It covers the
    /// track, or its decode ended with no audio, and then it has no peaks.
    pub waveform_complete: bool,
    /// Whether the track's file is cut off: it ends at
    /// `waveform_coverage_seconds`, before the length its header gives.
    pub waveform_ends_early: bool,
    pub sample_rate_hz: u32,
    /// The track the snapshot is of (`AnalysisCommand::SetTrack`'s token).
    /// A snapshot of an earlier track can still be queued when the next
    /// one starts; the bridge applies only the current track's.
    pub track_token: u64,
}

/// How the UI's ring takes the columns of the session a reset starts.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ColumnPlacement {
    /// In the order they come, as a session's that started, or last
    /// sought, in rolling mode; also on chunks other than resets.
    #[default]
    InOrder,
    /// Where their column puts them, as a session's that started, or last
    /// sought, in centered mode: it sends the columns left of its playhead
    /// after it, and after a switch to rolling mode the history left of its
    /// first.
    ByColumn,
}

#[derive(Debug, Clone)]
pub struct PrecomputedSpectrogramChunk {
    pub track_token: u64,
    pub generation: u64,
    /// Packed column data: `column_count` × `channel_count` × `bins_per_column` bytes.
    /// Within each column, all channels are contiguous.
    pub columns_u8: Vec<u8>,
    pub bins_per_column: u16,
    pub column_count: u16,
    pub channel_count: u8,
    pub start_column_index: u32,
    pub total_columns_estimate: u32,
    pub sample_rate_hz: u32,
    pub hop_size: u32,
    /// The FFT size of the columns' spectra (0 if unknown). A bin is
    /// `sample_rate_hz / fft_size` Hz wide: with the frequency cap on, a
    /// column holds fewer than `fft_size / 2 + 1` bins, so its bin count no
    /// longer tells the frequency of its bins.
    pub fft_size: u32,
    pub coverage_seconds: f32,
    pub complete: bool,
    /// When true, the C++ ring buffer should be cleared and the epoch reset.
    /// Emitted after a hard seek outside the buffered range.
    pub buffer_reset: bool,
    /// When true, the UI should discard previous-track history instead of
    /// preserving rolling continuity across the reset handoff.
    pub clear_history: bool,
    /// On a reset that starts a session's columns, how the UI's ring takes
    /// them. The worker's view, not the UI's when the reset arrives,
    /// decides how its session sends them (#625).
    pub column_placement: ColumnPlacement,
    /// The widget width the session decodes for, in logical pixels (0 if
    /// unknown). The UI sizes its ring for at least this width, so the ring
    /// holds the session's lookahead even in a narrower view.
    pub widget_width: u32,
    /// The frames of the file the session's columns are of, as the decoder
    /// places its centered views by them (0 if unknown, or if the columns go
    /// on from an earlier file's). With the FFT size, the UI reckons where
    /// a session at another zoom will end ([`spectrogram_decoded_end_column`]).
    pub track_frames: u64,
    /// The column after the session's last of the track, where the
    /// decoder's centered views end: the end it reached, or until then the
    /// end [`spectrogram_decoded_end_column`] reckons from the file's
    /// frames at the session's own zoom (0 if unknown, as `track_frames`).
    /// The UI's centered view ends there too; the column estimate only
    /// sizes its buffers when this is known.
    pub end_column: u32,
    /// A hand-over, on a chunk with no columns that resets nothing: the
    /// columns the UI holds of a token from this one to `track_token` are
    /// `track_token`'s from now on, as when the same file plays again from
    /// its start and the session that follows decodes the same columns.
    /// Every token in that range is a play of the same file (0: none).
    pub replaces_token: u64,
}

#[derive(Debug, Clone)]
pub enum AnalysisEvent {
    Snapshot(AnalysisSnapshot),
    PrecomputedSpectrogramChunk(PrecomputedSpectrogramChunk),
    /// Part of the analysis stopped working; the message is for the user.
    WorkerFailed(String),
    /// The overview decode found the file at `path` cut off; the message is
    /// for the user.
    FileEndsEarly {
        path: PathBuf,
        message: String,
    },
}

pub(crate) struct SpectrogramOutputRoute {
    pub sender: Sender<AnalysisEvent>,
    pub generation: Arc<AtomicU64>,
    pub stops: Arc<SpectrogramStops>,
}

/// The spectrogram deactivations the analysis thread has carried out, and
/// the decode generation the latest one made. A spectral chunk that reaches
/// the frontend after the deactivation and is not newer than that
/// generation is from before it; showing a view again starts a newer one.
/// The frontend reads this to tell the two apart without a field in the
/// chunks.
#[derive(Debug, Default)]
pub struct SpectrogramStops {
    count: AtomicU64,
    generation: AtomicU64,
}

impl SpectrogramStops {
    fn record(&self, generation: u64) {
        self.generation.store(generation, Ordering::Relaxed);
        // Publishes the generation with the count.
        self.count.fetch_add(1, Ordering::Release);
    }

    /// How many deactivations there have been, and the generation the
    /// latest made.
    pub fn load(&self) -> (u64, u64) {
        let count = self.count.load(Ordering::Acquire);
        (count, self.generation.load(Ordering::Relaxed))
    }
}

pub struct AnalysisEngine {
    tx: Sender<AnalysisCommand>,
    pending_resets: Arc<AtomicUsize>,
    /// Tells the threads to stop waiting on their output and decodes.
    closed: Arc<AtomicBool>,
    spectrogram_decode_generation: Arc<AtomicU64>,
    /// The analysis, file helper, waveform decode, and spectrogram decode
    /// threads.
    threads: Vec<JoinableThread>,
}

/// How long dropping the engine waits for its threads. Each checks for
/// shutdown between decoded chunks, which take milliseconds; the rest
/// covers closing a `GStreamer` pipeline and the waveform database.
pub(crate) const ANALYSIS_SHUTDOWN_TIMEOUT: Duration = Duration::from_secs(2);

/// The unit the track-length estimates count columns in: frames / 1024.
/// It is a number of samples, whatever the rate; sessions scale it to
/// their own column hop.
const ESTIMATE_COLUMN_FRAMES: usize = 1024;

pub use centered_view::decoded_end_column as spectrogram_decoded_end_column;
pub use centered_view::fit_zoom as spectrogram_fit_zoom;
pub use column_hop::effective_zoom as spectrogram_effective_zoom;
pub use column_hop::reference_hop as spectrogram_reference_hop;
pub use column_hop::render_zoom as spectrogram_render_zoom;

/// The column hop that spectrogram sessions report at `zoom_level` for
/// audio at `sample_rate`, which tells Qt whether data is for the zoom it
/// asked for.
#[must_use]
pub fn spectrogram_column_hop(sample_rate: u32, zoom_level: f32) -> usize {
    column_hop::column_hop(sample_rate, zoom_level)
}

/// The zoom the spectrogram moves to when `requested` is asked of it at
/// `current`, or `None` when it keeps `current`. Qt mirrors this through
/// the FFI to know which data to wait for.
#[must_use]
pub fn accepted_spectrogram_zoom(current: f32, requested: f32) -> Option<f32> {
    let requested = requested.clamp(column_hop::MIN_ZOOM, column_hop::MAX_ZOOM);
    // Qt re-sends the zoom on width changes too (via the widthSettleTimer
    // after a fullscreen toggle) with the unchanged zoom.  Restarting the
    // session in that case wipes the ring and flashes black for ~100 ms
    // while the decoder catches up — but the existing session's data is
    // still valid at the same hop. Width commands already refill missing
    // history or extend the worker's lookahead.
    if (current - requested).abs() < 0.001 {
        None
    } else {
        Some(requested)
    }
}

#[derive(Debug, Clone)]
struct WaveformDecodeJob {
    track_token: u64,
    path: PathBuf,
    /// Whether to decode the overview, which a saved one makes needless.
    decode: bool,
}

// The bools in this struct are independent flags with distinct semantics;
// collapsing them into enums or a bitset would reduce clarity without benefit.
#[allow(clippy::struct_excessive_bools)]
struct AnalysisRuntimeState {
    snapshot: AnalysisSnapshot,
    pending_channels: Vec<AnalysisSpectrogramChannel>,
    waveform_dirty: bool,
    last_emit: std::time::Instant,
    fft_size: usize,
    /// Whether sessions send only the bins up to the frequency cap.
    frequency_cap: bool,
    zoom_level: f32,
    /// Actual pixel width of the spectrogram widget, used to compute
    /// the decode margin and lookahead dynamically.  Updated from the
    /// frontend on resize.
    spectrogram_widget_width: u32,
    /// The width the live worker session decodes for: the widget width
    /// when it started, raised while it runs when the widget grows, as a
    /// fullscreen toggle that keeps the zoom level does without a restart.
    /// It sizes the session's lookahead, and every chunk of the session
    /// carries it, so the UI's ring holds what the session sends. A
    /// narrower widget gets a narrower lookahead from its next session.
    spectrogram_session_widget_width: u32,
    spectrogram_view_mode: SpectrogramViewMode,
    spectrogram_active: bool,
    /// Where deactivations are published for the frontend.
    spectrogram_stops: Arc<SpectrogramStops>,
    active_track_token: u64,
    active_track_path: Option<PathBuf>,
    /// The first token of the plays of the active file one after another,
    /// each a replay of the one before (the active token where it is not a
    /// replay): a hand-over gives the UI the columns of any of them, as it
    /// may not have had those of the one between, whose refill a later one
    /// superseded.
    replay_origin_token: u64,
    /// Display mode (Rolling/Centered) — forwarded to decode worker for rate throttle.
    display_mode: SpectrogramDisplayMode,
    /// Does file and database work, so this thread never waits on it.
    track_io: Sender<TrackIoRequest>,
    /// The requests this state sent when it was created for a test.
    #[cfg(test)]
    track_io_requests: Receiver<TrackIoRequest>,
    /// Whether the file helper has stopped; its work is done without it.
    track_io_lost: bool,
    /// The track whose stamp and saved waveform the helper is reading.
    pending_track_load: Option<u64>,
    /// Formats the helper found, or the spectrogram worker read from the
    /// files it opened, by file.
    formats: FormatCache,
    /// The track whose format the spectrogram worker has reported. Its
    /// decoder knows the format better than the file helper's probe.
    worker_format_track: Option<u64>,
    /// A rolling gapless switch to this track that continued the worker's
    /// timeline on a format known before the switch, with the session's
    /// effective rate and channel count before it.  The file may have
    /// changed since; the helper's reply for the track tells.
    unconfirmed_continuation: Option<(u64, u32, usize)>,
    /// The gapless successor whose format the helper is probing, with the
    /// request's number.
    pending_candidate: Option<(u64, PathBuf)>,
    next_candidate_request: u64,
    /// Cumulative offset added to playback positions before forwarding
    /// to the spectrogram worker.  Translates the new track's position
    /// (which resets to 0) into the worker's continuous coordinate
    /// space so `PositionUpdate(0.0)` doesn't trigger a backward seek.
    spectrogram_position_offset: f64,
    /// Where the worker's timeline reaches the staged rolling continuation,
    /// in seconds, when the worker opened it before the track switch.
    staged_continuation_start: Option<(PathBuf, f64)>,
    /// A rolling switch to a continuation the worker had not opened yet.
    /// Until it reports where the file starts on its timeline, the position
    /// offset counts the outgoing track as ending at its last position.
    provisional_continuation: Option<PathBuf>,
    /// The file the worker's session decodes, as far as this thread knows:
    /// the one its last session opened, or the continuation it reported it
    /// went on with since.
    worker_file: Option<PathBuf>,
    /// A continuation handed to the worker that it may have gone on with
    /// without reporting it yet. Cancelling one cannot undo it once the
    /// worker has taken it, so only a report or a new session clears this.
    worker_continuation: Option<PathBuf>,
    /// Last raw position forwarded to the spectrogram worker, used to
    /// compute the offset at gapless transitions.
    last_spectrogram_position: f64,
    /// Where a centered view the user moved away from the playhead is
    /// centred, in seconds of the active track: sessions decode around it
    /// rather than around the playhead. `None` while the view follows the
    /// playhead, and in rolling mode.
    spectrogram_view_anchor: Option<f64>,
    /// Whether the live session was told of a view the user moved, since it
    /// started: its columns may be around that view.
    spectrogram_session_moved: bool,
    /// Start position (seconds) of the current spectrogram decode session.
    /// Used to determine whether a seek falls within the already-decoded
    /// window, avoiding unnecessary session restarts.
    spectrogram_session_start: f64,
    /// The margin (in seconds) that was used when the current session
    /// started.  Used in the seek-within-window check so that widget
    /// width changes (e.g. entering/exiting fullscreen) don't shrink
    /// the effective window below the actual decode extent.
    spectrogram_session_margin: f64,
    /// Suppresses the next `PositionUpdate` forwarded to the spectrogram
    /// worker after a centered-mode seek.  Without this, the position
    /// update from the playback snapshot can reach the worker before the
    /// `NewTrack` command, causing the old session to seek to the new
    /// position and produce a brief flash of content at the playhead
    /// before the new session replaces it.
    suppress_next_spectrogram_position_update: bool,
    /// Compatibility params for the active spectrogram worker session.
    /// Updated on every session start and track change so the staging
    /// preflight can compare candidate files against the live session.
    active_session_effective_rate: u32,
    active_session_channel_count: usize,
    /// Path of the next track for which an early `ContinueWithFile` was
    /// sent to the worker.  Consumed at commit time (`handle_track_change`).
    staged_continuation_path: Option<PathBuf>,
    /// Receiver for pre-decoded centered-mode chunks from the staging
    /// thread.  Each chunk has `track_token: 0` (placeholder).
    staged_centered_rx: Option<Receiver<PrecomputedSpectrogramChunk>>,
    /// Stop flag shared with the staging thread.
    staged_centered_stop: Option<Arc<AtomicBool>>,
    /// The staging thread.
    staged_centered_thread: Option<JoinableThread>,
    /// Path of the file being pre-decoded for centered gapless.
    staged_centered_path: Option<PathBuf>,
    /// Staging threads told to stop, which may still be opening their file.
    /// Each chunk receiver disconnects when its thread ends; they are joined
    /// only at shutdown.
    retired_staging: Vec<(JoinableThread, Receiver<PrecomputedSpectrogramChunk>)>,
    /// Holds staging threads before they open their file, for tests.
    #[cfg(test)]
    staging_open_gate: Option<Receiver<()>>,
}

/// How a spectrogram session starts.
#[derive(Default)]
struct SessionStart {
    start_seconds: f64,
    target_position_seconds: f64,
    emit_initial_reset: bool,
    clear_history_on_reset: bool,
    /// Continue the current generation instead of superseding it, for a
    /// gapless switch whose outgoing session finishes its stream first, or
    /// a restart after the session of the generation has ended.
    continue_generation: bool,
    handoff: SessionHandoff,
}

/// The analysis thread's channels to the file helper.
struct TrackIoChannels {
    requests: Sender<TrackIoRequest>,
    replies: Receiver<TrackIoReply>,
}

impl AnalysisEngine {
    #[must_use]
    #[cfg_attr(
        not(feature = "profiling-logs"),
        allow(unused_variables, unused_assignments)
    )]
    pub fn new() -> (Self, Receiver<AnalysisEvent>) {
        Self::new_with_spectrogram_output(None)
    }

    pub(crate) fn new_with_spectrogram_output(
        spectral_route: Option<SpectrogramOutputRoute>,
    ) -> (Self, Receiver<AnalysisEvent>) {
        let (cmd_tx, cmd_rx) = unbounded::<AnalysisCommand>();
        let (event_tx, event_rx) = unbounded::<AnalysisEvent>();

        let waveform_tx = cmd_tx.clone();
        let (waveform_job_tx, waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = Arc::new(AtomicU64::new(0));
        let closed = Arc::new(AtomicBool::new(false));
        let mut threads = Vec::with_capacity(4);
        let (track_io_tx, track_io_rx) = unbounded::<TrackIoRequest>();
        let (track_io_reply_tx, track_io_reply_rx) = unbounded::<TrackIoReply>();
        threads.extend(spawn_track_io(track_io_rx, track_io_reply_tx));
        threads.extend(spawn_waveform_decode_worker(
            waveform_job_rx,
            waveform_tx,
            Arc::clone(&waveform_decode_active_token),
            Arc::clone(&closed),
        ));

        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let route = spectral_route.unwrap_or_else(|| SpectrogramOutputRoute {
            sender: event_tx.clone(),
            generation: Arc::new(AtomicU64::new(0)),
            stops: Arc::default(),
        });
        let spectrogram_decode_generation = route.generation;
        let spectrogram_stops = route.stops;
        let pending_resets = Arc::new(AtomicUsize::new(0));
        let event_tx = AnalysisOutputs {
            spectra: route.sender,
            snapshots: event_tx,
            generation: Arc::clone(&spectrogram_decode_generation),
            pending_resets: Arc::clone(&pending_resets),
            closed: Arc::clone(&closed),
        };
        let worker_columns_produced = Arc::new(AtomicU64::new(0));
        let worker_track_length = Arc::new(PublishedTrackLength::default());
        let spectrogram_status = SpectrogramWorkerStatus::default();
        let (session_report_tx, session_report_rx) = unbounded::<SessionReport>();
        threads.extend(spawn_spectrogram_decode_worker(
            spectrogram_cmd_rx,
            event_tx.clone(),
            Arc::clone(&spectrogram_decode_generation),
            Arc::clone(&worker_columns_produced),
            Arc::clone(&worker_track_length),
            session_report_tx,
            &spectrogram_status,
        ));

        threads.extend(spawn_analysis_worker(
            cmd_rx,
            event_tx,
            waveform_job_tx,
            waveform_decode_active_token,
            TrackIoChannels {
                requests: track_io_tx,
                replies: track_io_reply_rx,
            },
            SpectrogramWorkerHandles {
                cmd_tx: spectrogram_cmd_tx,
                decode_generation: Arc::clone(&spectrogram_decode_generation),
                stops: spectrogram_stops,
                columns_produced: worker_columns_produced,
                track_length: worker_track_length,
                status: spectrogram_status,
                reports: session_report_rx,
            },
        ));

        (
            Self {
                tx: cmd_tx,
                pending_resets,
                closed,
                spectrogram_decode_generation,
                threads,
            },
            event_rx,
        )
    }

    pub fn command(&self, cmd: AnalysisCommand) {
        let resets = resets_spectral_stream(&cmd);
        if resets {
            self.pending_resets.fetch_add(1, Ordering::Relaxed);
        }
        if self.tx.send(cmd).is_err() && resets {
            self.pending_resets.fetch_sub(1, Ordering::Relaxed);
        }
    }

    #[must_use]
    pub fn sender(&self) -> Sender<AnalysisCommand> {
        self.tx.clone()
    }

    /// Stop the threads and wait for them, up to a bound. Returns how many
    /// are still running.
    ///
    /// Other senders, such as the playback engine, keep the command channel
    /// open, and the threads hold each other's channels, so none of them
    /// would see a disconnect. The analysis thread stops on `Shutdown`,
    /// which closes the waveform and spectrogram workers' channels.
    fn stop_threads(&mut self) -> usize {
        // Free a send blocked on a full spectral stream, and end the
        // current decodes, before the analysis thread gets to `Shutdown`.
        self.closed.store(true, Ordering::Relaxed);
        self.spectrogram_decode_generation
            .fetch_add(1, Ordering::Relaxed);
        let _ = self.tx.send(AnalysisCommand::Shutdown);
        let deadline = std::time::Instant::now() + ANALYSIS_SHUTDOWN_TIMEOUT;
        self.threads
            .drain(..)
            .map(|thread| thread.join_by(deadline))
            .filter(|joined| !joined)
            .count()
    }

    /// An engine whose commands go to `tx` instead of analysis threads.
    #[cfg(test)]
    pub(crate) fn from_command_sender(tx: Sender<AnalysisCommand>) -> Self {
        Self {
            tx,
            pending_resets: Arc::new(AtomicUsize::new(0)),
            closed: Arc::new(AtomicBool::new(false)),
            spectrogram_decode_generation: Arc::new(AtomicU64::new(0)),
            threads: Vec::new(),
        }
    }

    /// How many of the engine's threads are still running.
    #[cfg(test)]
    fn running_threads(&self) -> usize {
        self.threads
            .iter()
            .filter(|thread| thread.is_running())
            .count()
    }
}

impl Drop for AnalysisEngine {
    fn drop(&mut self) {
        let running = self.stop_threads();
        if running > 0 {
            eprintln!(
                "[ferrous] {running} analysis thread(s) did not stop within {} s",
                ANALYSIS_SHUTDOWN_TIMEOUT.as_secs()
            );
        }
    }
}

struct AnalysisContext<'a> {
    event_tx: &'a dyn AnalysisEventOutput,
    waveform_job_tx: &'a Sender<WaveformDecodeJob>,
    waveform_decode_active_token: &'a AtomicU64,
    spectrogram_cmd_tx: &'a Sender<SpectrogramWorkerCommand>,
    spectrogram_decode_generation: &'a AtomicU64,
    /// Absolute column count the spectrogram decode worker has produced
    /// for its current session.  Read by the analysis thread when a
    /// gapless transition commits so it can emit a finalize chunk for
    /// the outgoing track with the true decoded extent.
    spectrogram_decode_columns_produced: &'a AtomicU64,
    /// The length of the file a worker session opened last, after its
    /// file probe.  Read by the analysis thread, for the active track's
    /// file only, to model the centered display's visible left edge
    /// (full-track lock / EOF detach) when sizing decode windows.
    spectrogram_track_length: &'a PublishedTrackLength,
}

impl AnalysisRuntimeState {
    /// A state whose file helper requests can be read from
    /// `track_io_requests`.
    #[cfg(test)]
    fn new() -> Self {
        let (track_io, track_io_requests) = unbounded();
        let mut state = Self::with_track_io(track_io);
        state.track_io_requests = track_io_requests;
        state
    }

    fn with_track_io(track_io: Sender<TrackIoRequest>) -> Self {
        Self {
            snapshot: AnalysisSnapshot {
                sample_rate_hz: 48_000,
                ..AnalysisSnapshot::default()
            },
            pending_channels: Vec::new(),
            waveform_dirty: false,
            last_emit: std::time::Instant::now(),
            fft_size: 8192,
            frequency_cap: false,
            zoom_level: 1.0,
            spectrogram_widget_width: 1920,
            spectrogram_session_widget_width: 1920,
            spectrogram_view_mode: SpectrogramViewMode::Downmix,
            spectrogram_active: true,
            spectrogram_stops: Arc::default(),
            active_track_token: 0,
            active_track_path: None,
            replay_origin_token: 0,
            display_mode: SpectrogramDisplayMode::Rolling,
            track_io,
            #[cfg(test)]
            track_io_requests: crossbeam_channel::never(),
            track_io_lost: false,
            pending_track_load: None,
            formats: FormatCache::default(),
            worker_format_track: None,
            unconfirmed_continuation: None,
            pending_candidate: None,
            next_candidate_request: 0,
            spectrogram_position_offset: 0.0,
            staged_continuation_start: None,
            provisional_continuation: None,
            worker_file: None,
            worker_continuation: None,
            last_spectrogram_position: 0.0,
            spectrogram_view_anchor: None,
            spectrogram_session_moved: false,
            spectrogram_session_start: 0.0,
            spectrogram_session_margin: 30.0,
            suppress_next_spectrogram_position_update: false,
            active_session_effective_rate: 0,
            active_session_channel_count: 0,
            staged_continuation_path: None,
            staged_centered_rx: None,
            staged_centered_stop: None,
            staged_centered_thread: None,
            staged_centered_path: None,
            retired_staging: Vec::new(),
            #[cfg(test)]
            staging_open_gate: None,
        }
    }

    #[allow(clippy::too_many_lines)]
    fn handle_command(&mut self, cmd: AnalysisCommand, ctx: &AnalysisContext<'_>) {
        match cmd {
            AnalysisCommand::SetTrack {
                ref path,
                reset_spectrogram,
                track_token,
                gapless,
            } => {
                profile_eprintln!(
                    "[analysis] SetTrack path={} token={track_token} gapless={gapless} reset_spec={reset_spectrogram}",
                    path.file_name().unwrap_or_default().to_string_lossy(),
                );
                self.handle_track_change(
                    path.clone(),
                    reset_spectrogram,
                    gapless,
                    track_token,
                    ctx,
                );
            }
            AnalysisCommand::ResetSpectrogram => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
            }
            AnalysisCommand::SetSampleRate(rate) => {
                if rate > 0 {
                    self.snapshot.sample_rate_hz = rate;
                    self.emit_snapshot(ctx.event_tx, true);
                }
            }
            AnalysisCommand::SetFftSize(size) => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                self.fft_size = size.clamp(512, 8192).next_power_of_two();
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
                let target = self.last_spectrogram_position;
                let start =
                    self.spectrogram_restart_start_seconds(self.spectrogram_view_position(), ctx);
                self.start_spectrogram_session_with_target(start, target, true, true, ctx);
            }
            AnalysisCommand::SetSpectrogramFrequencyCap(capped) => {
                if capped == self.frequency_cap {
                    return;
                }
                // The columns of the band shown so far have another bin
                // count: a session for the new band replaces them, as one
                // for another FFT size does.
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                self.frequency_cap = capped;
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
                let target = self.last_spectrogram_position;
                let start =
                    self.spectrogram_restart_start_seconds(self.spectrogram_view_position(), ctx);
                self.start_spectrogram_session_with_target(start, target, true, true, ctx);
            }
            AnalysisCommand::SetSpectrogramActive(active) => {
                self.set_spectrogram_active(active, ctx);
            }
            AnalysisCommand::SetSpectrogramWidgetWidth(width) => {
                let retained_start = self.centered_retained_start_seconds(ctx);
                let w = width.max(320);
                self.spectrogram_widget_width = w;
                if w > self.spectrogram_session_widget_width {
                    let visible_left = self.centered_visible_left_edge_seconds(
                        self.spectrogram_view_position(),
                        w,
                        ctx,
                    );
                    // A wider ring cannot restore columns skipped by an earlier
                    // seek or already evicted at the OLD capacity. Refill only
                    // when the enlarged centered viewport exposes that history.
                    if self.spectrogram_active
                        && self.active_track_path.is_some()
                        && self.display_mode == SpectrogramDisplayMode::Centered
                        && visible_left < retained_start
                    {
                        let keeps_columns = self.ring_holds_the_tracks_own_columns();
                        self.clear_early_continuation(ctx);
                        self.cancel_centered_staging();
                        self.refill_centered_spectrogram(
                            self.last_spectrogram_position,
                            keeps_columns,
                            ctx,
                        );
                    } else {
                        // Existing history covers the left edge; let the worker
                        // extend its lookahead without clearing the Qt ring.
                        // The session now decodes for the wider view, and
                        // its window reaches as far.
                        self.spectrogram_session_widget_width = w;
                        self.spectrogram_session_margin = self
                            .spectrogram_session_margin
                            .max(self.centered_margin_seconds());
                        let _ = ctx
                            .spectrogram_cmd_tx
                            .send(SpectrogramWorkerCommand::UpdateWidgetWidth { widget_width: w });
                    }
                }
            }
            AnalysisCommand::SetSpectrogramZoomLevel(level) => {
                // Skip the restart when the zoom level hasn't actually changed.
                let Some(level) = accepted_spectrogram_zoom(self.zoom_level, level) else {
                    return;
                };
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                self.zoom_level = level;
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
                let target = self.last_spectrogram_position;
                let start =
                    self.spectrogram_restart_start_seconds(self.spectrogram_view_position(), ctx);
                self.start_spectrogram_session_with_target(start, target, true, true, ctx);
            }
            AnalysisCommand::SetSpectrogramViewMode(view_mode) => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                profile_eprintln!("[analysis] SetSpectrogramViewMode({view_mode:?})");
                self.spectrogram_view_mode = view_mode;
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
                let target = self.last_spectrogram_position;
                let start =
                    self.spectrogram_restart_start_seconds(self.spectrogram_view_position(), ctx);
                self.start_spectrogram_session_with_target(start, target, true, true, ctx);
            }
            AnalysisCommand::SetSpectrogramDisplayMode(mode) => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                profile_eprintln!("[analysis] SetSpectrogramDisplayMode({mode:?})");
                // A rolling view follows playback. A session that decoded a
                // centered view the user moved away has its columns around
                // that view, not the playhead's history: a fresh one at the
                // playhead decodes that history, as for a view shown again.
                // The UI follows the playhead again before it switches, so
                // the anchor may be gone already while the session, which
                // takes the two together, has not left the view.
                let rolling = mode == SpectrogramDisplayMode::Rolling;
                if rolling {
                    self.spectrogram_view_anchor = None;
                }
                let restart_at_playhead =
                    rolling && std::mem::take(&mut self.spectrogram_session_moved);
                self.display_mode = mode;
                let _ = ctx
                    .spectrogram_cmd_tx
                    .send(SpectrogramWorkerCommand::SetDisplayMode(mode));
                if restart_at_playhead {
                    let target = self.last_spectrogram_position;
                    let start = (target - (self.centered_margin_seconds() - 2.0).max(0.0)).max(0.0);
                    self.start_spectrogram_session_with_target(start, target, true, true, ctx);
                }
            }
            AnalysisCommand::RestartCurrentTrack {
                position_seconds,
                clear_history,
            } => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
                profile_eprintln!(
                    "[analysis] RestartCurrentTrack pos={position_seconds:.2} clear_history={clear_history}"
                );
                // The restart re-anchors the transport, as a rolling replay
                // after a stop does.  Keep the canonical position in sync so
                // a following zoom/view restart does not resurrect an older
                // playhead and decode a window Qt is not rendering.  A
                // centered stop seeks to 0 instead, which sets it as well.
                self.last_spectrogram_position = position_seconds;
                // The track starts over: its view follows the playhead.
                self.spectrogram_view_anchor = None;
                self.reset_spectrogram_state();
                self.emit_snapshot(ctx.event_tx, true);
                let start = self.spectrogram_restart_start_seconds(position_seconds, ctx);
                self.start_spectrogram_session_with_target(
                    start,
                    position_seconds,
                    true,
                    clear_history,
                    ctx,
                );
            }
            AnalysisCommand::PositionUpdate(position_seconds) => {
                if heartbeat_trace_enabled() {
                    profile_eprintln!("[analysis] PositionUpdate pos={position_seconds:.2}");
                }
                self.update_spectrogram_position(position_seconds, ctx);
            }
            AnalysisCommand::SeekPosition(position_seconds) => {
                profile_eprintln!("[analysis] SeekPosition pos={position_seconds:.2}");
                self.seek_spectrogram_position(position_seconds, ctx);
            }
            AnalysisCommand::SetSpectrogramViewAnchor {
                track_token,
                center_seconds,
            } => {
                // An anchor sent for the track before a track change, which
                // the UI's view of the new track follows the playhead of.
                if track_token != self.active_track_token {
                    return;
                }
                self.set_spectrogram_view_anchor(center_seconds, ctx);
            }
            AnalysisCommand::WaveformProgress {
                track_token,
                update,
            } => self.handle_waveform_progress(track_token, update, ctx.event_tx),
            AnalysisCommand::PrepareGaplessContinuation { path } => {
                self.handle_prepare_gapless_continuation(path, ctx);
            }
            AnalysisCommand::CancelStagedContinuation => {
                self.cancel_centered_staging();
                self.staged_continuation_start = None;
                if self.staged_continuation_path.take().is_some() {
                    let _ = ctx
                        .spectrogram_cmd_tx
                        .send(SpectrogramWorkerCommand::CancelPendingContinue);
                    // Restart — the worker may have consumed the
                    // continuation and be decoding the wrong file.
                    self.reset_position_offset();
                    let target = self.last_spectrogram_position;
                    self.start_spectrogram_session_with_target(
                        target, target, true,  // emit_initial_reset — triggers UI truncation
                        false, // clear_history — preserve rolling history
                        ctx,
                    );
                }
            }
            AnalysisCommand::ClearStagedContinuation => {
                self.clear_early_continuation(ctx);
                self.cancel_centered_staging();
            }
            AnalysisCommand::RemapPaths(renames) => self.remap_paths(renames, ctx),
            AnalysisCommand::Shutdown => {
                // Ends any decode session a command before this one started.
                ctx.spectrogram_decode_generation
                    .fetch_add(1, Ordering::Relaxed);
                self.cancel_centered_staging();
                // Leave time for the engine, which waits for this thread.
                let deadline = Instant::now() + ANALYSIS_SHUTDOWN_TIMEOUT / 2;
                for (thread, _) in self.retired_staging.drain(..) {
                    thread.join_by(deadline);
                }
            }
        }
    }

    /// Follow files renamed on disk without restarting anything: a later
    /// restart of the current track, or a staged successor, opens the file
    /// at its new path, and cached waveforms stay with their files.
    fn remap_paths(&mut self, renames: Arc<PathRenames>, ctx: &AnalysisContext<'_>) {
        for path in [
            &mut self.active_track_path,
            &mut self.staged_continuation_path,
            &mut self.staged_centered_path,
            &mut self.provisional_continuation,
            &mut self.worker_file,
            &mut self.worker_continuation,
        ]
        .into_iter()
        .flatten()
        {
            remap_path(path, &renames);
        }
        if let Some((_, path)) = self.pending_candidate.as_mut() {
            remap_path(path, &renames);
        }
        // A start the worker reported stays with its file, which the switch
        // names by its new path.
        if let Some((path, _)) = self.staged_continuation_start.as_mut() {
            remap_path(path, &renames);
        }
        self.formats.remap(&renames);
        // The helper keeps the decoded waveforms, and the worker opens a
        // gapless continuation, or a session it has not started yet, later.
        let _ = self
            .track_io
            .send(TrackIoRequest::RemapPaths(Arc::clone(&renames)));
        let _ = ctx
            .spectrogram_cmd_tx
            .send(SpectrogramWorkerCommand::RemapPaths(renames));
    }

    fn set_spectrogram_active(&mut self, active: bool, ctx: &AnalysisContext<'_>) {
        if self.spectrogram_active == active {
            return;
        }
        self.spectrogram_active = active;
        self.suppress_next_spectrogram_position_update = false;
        if active {
            let target = self.last_spectrogram_position;
            let start = if self.display_mode == SpectrogramDisplayMode::Rolling {
                // Restore a viewport of history when a hidden rolling view returns.
                (target - (self.centered_margin_seconds() - 2.0).max(0.0)).max(0.0)
            } else {
                self.spectrogram_restart_start_seconds(self.spectrogram_view_position(), ctx)
            };
            self.start_spectrogram_session_with_target(start, target, true, true, ctx);
        } else {
            let generation = ctx
                .spectrogram_decode_generation
                .fetch_add(1, Ordering::Relaxed)
                + 1;
            // No session starts while inactive, so every chunk from now on
            // that is not newer is stale.
            self.spectrogram_stops.record(generation);
            self.clear_early_continuation(ctx);
            self.cancel_centered_staging();
            let _ = ctx
                .spectrogram_cmd_tx
                .send(SpectrogramWorkerCommand::StopSession);
        }
    }

    /// Send an early `ContinueWithFile` to the live worker so it writes
    /// next-track columns directly into the ring — zero gap.  Rolling
    /// mode only; centered mode needs fresh `NewTrack` with 0-based
    /// indices at commit time.  Called from `about-to-finish`.
    ///
    /// The successor must match the live session's format. A format the
    /// file helper found before is used at once; otherwise the helper
    /// probes the file, and the staging continues when it answers.
    fn handle_prepare_gapless_continuation(&mut self, path: PathBuf, ctx: &AnalysisContext<'_>) {
        if !self.spectrogram_active {
            return;
        }
        // Cancel any prior pending work for both modes.
        self.clear_early_continuation(ctx);
        self.cancel_centered_staging();

        let cached = self.formats.get(&path).map(|probed| probed.format);
        // A format the worker read when it decoded the file before.
        if let Some(known @ TrackFormat::Known { .. }) = cached {
            self.stage_successor_if_compatible(path, known, ctx);
            return;
        }

        // For raw surround files (AC3/DTS), Symphonia can't probe the
        // format and a GStreamer pipeline is too expensive.  Same-extension
        // surround transitions are virtually always compatible (same rate
        // and channel layout), so proceed optimistically — the worker
        // validates and falls back to NewTrack if wrong.
        #[cfg(feature = "gst")]
        let surround_optimistic = is_raw_surround_file(&path)
            && self
                .active_track_path
                .as_deref()
                .is_some_and(|active| same_surround_extension(active, &path));
        #[cfg(not(feature = "gst"))]
        let surround_optimistic = false;
        if surround_optimistic {
            self.stage_successor(path, true, ctx);
            return;
        }

        if let Some(format) = format_from_name(&path).or(cached) {
            self.stage_successor_if_compatible(path, format, ctx);
            return;
        }
        self.next_candidate_request += 1;
        let request = self.next_candidate_request;
        let probe = TrackIoRequest::ProbeCandidate {
            request,
            path: path.clone(),
        };
        if self.track_io.send(probe).is_ok() {
            self.pending_candidate = Some((request, path));
        }
    }

    fn handle_candidate_probed(
        &mut self,
        request: u64,
        stamp: Option<WaveformSourceStamp>,
        format: TrackFormat,
        ctx: &AnalysisContext<'_>,
    ) {
        // Anything that dropped the staging since has dropped the request.
        let Some((_, path)) = self
            .pending_candidate
            .take_if(|(pending, _)| *pending == request)
        else {
            return;
        };
        self.formats.insert(path.clone(), format, stamp);
        if self.spectrogram_active {
            self.stage_successor_if_compatible(path, format, ctx);
        }
    }

    fn stage_successor_if_compatible(
        &mut self,
        path: PathBuf,
        format: TrackFormat,
        ctx: &AnalysisContext<'_>,
    ) {
        let TrackFormat::Known {
            sample_rate,
            channels,
        } = format
        else {
            profile_eprintln!(
                "[analysis] staged: cannot read candidate {}",
                path.display(),
            );
            return;
        };
        let cand_channel_count = match self.spectrogram_view_mode {
            SpectrogramViewMode::Downmix => 1,
            SpectrogramViewMode::PerChannel => channels,
        };
        if sample_rate != self.active_session_effective_rate
            || cand_channel_count != self.active_session_channel_count
        {
            profile_eprintln!(
                "[analysis] staged: incompatible (rate {}!={} ch {}!={}), skipping",
                sample_rate,
                self.active_session_effective_rate,
                cand_channel_count,
                self.active_session_channel_count,
            );
            return;
        }
        self.stage_successor(path, false, ctx);
    }

    // `optimistic` is only logged.
    #[cfg_attr(not(feature = "profiling-logs"), allow(unused_variables))]
    fn stage_successor(&mut self, path: PathBuf, optimistic: bool, ctx: &AnalysisContext<'_>) {
        if self.display_mode == SpectrogramDisplayMode::Rolling {
            // Rolling mode: send early ContinueWithFile to live worker.
            profile_eprintln!(
                "[analysis] early ContinueWithFile for {} optimistic={optimistic}",
                path.display(),
            );
            let _ = ctx
                .spectrogram_cmd_tx
                .send(SpectrogramWorkerCommand::ContinueWithFile {
                    path: path.clone(),
                    track_token: self.active_track_token,
                });
            self.worker_continuation = Some(path.clone());
            self.staged_continuation_path = Some(path);
            return;
        }
        // Centered mode: spawn staging decode thread.
        profile_eprintln!(
            "[analysis] centered staging for {} optimistic={optimistic}",
            path.display(),
        );
        let stop = Arc::new(AtomicBool::new(false));
        #[cfg(test)]
        let open_gate = self.staging_open_gate.clone();
        #[cfg(not(test))]
        let open_gate = None;
        // Without the thread there is nothing staged, and the switch
        // starts a fresh session.
        let Some((rx, thread)) = spawn_centered_staging_worker(
            path.clone(),
            self.fft_size,
            self.frequency_cap,
            self.zoom_level,
            self.spectrogram_view_mode,
            Arc::clone(&stop),
            open_gate,
        ) else {
            return;
        };
        self.staged_centered_rx = Some(rx);
        self.staged_centered_stop = Some(stop);
        self.staged_centered_thread = Some(thread);
        self.staged_centered_path = Some(path);
    }

    /// Positions are the playing file's from now on, as the worker's
    /// timeline is: no continuation's start is added to them.
    fn reset_position_offset(&mut self) {
        self.spectrogram_position_offset = 0.0;
        self.provisional_continuation = None;
    }

    /// Clear any early continuation, sending `CancelPendingContinue` to
    /// the worker if one was in flight.  Does NOT restart the session.
    fn clear_early_continuation(&mut self, ctx: &AnalysisContext<'_>) {
        self.pending_candidate = None;
        self.staged_continuation_start = None;
        if self.staged_continuation_path.take().is_some() {
            let _ = ctx
                .spectrogram_cmd_tx
                .send(SpectrogramWorkerCommand::CancelPendingContinue);
        }
    }

    /// Take the chunks the staging thread has decoded so far for the
    /// session showing them as `track_token`; the first carries the reset.
    ///
    /// The chunks have been accumulating in the channel for ~2 seconds and
    /// `try_iter()` grabs them all; the staging thread is told to stop and
    /// is not waited for.
    fn take_staged_centered_chunks(
        &mut self,
        track_token: u64,
    ) -> Vec<PrecomputedSpectrogramChunk> {
        let Some(rx) = self.staged_centered_rx.as_ref() else {
            return Vec::new();
        };
        let mut chunks: Vec<_> = rx.try_iter().collect();
        for chunk in &mut chunks {
            chunk.track_token = track_token;
        }
        if let Some(first) = chunks.first_mut() {
            first.buffer_reset = true;
            first.clear_history = true;
        }
        chunks
    }

    /// Stop any in-progress centered-mode staging and discard its chunks.
    /// The thread may be opening its file, which can take seconds, so it is
    /// not waited for here: it is kept to be joined at shutdown.
    fn cancel_centered_staging(&mut self) {
        self.pending_candidate = None;
        if let Some(stop) = self.staged_centered_stop.take() {
            stop.store(true, Ordering::Release);
        }
        let rx = self.staged_centered_rx.take();
        if let (Some(thread), Some(rx)) = (self.staged_centered_thread.take(), rx) {
            // Drop what the retired threads flushed. A thread whose
            // receiver disconnected has ended, or is about to.
            self.retired_staging.retain(|(_, rx)| loop {
                match rx.try_recv() {
                    Ok(_) => {}
                    Err(TryRecvError::Empty) => break true,
                    Err(TryRecvError::Disconnected) => break false,
                }
            });
            self.retired_staging.push((thread, rx));
        }
        self.staged_centered_path = None;
    }

    /// Rolling mode gapless: continue the existing decode session if
    /// format-compatible, or reset and start fresh when the format changed
    /// (e.g. 48 kHz/6ch → 44.1 kHz/2ch).
    fn handle_rolling_gapless(
        &mut self,
        path: &Path,
        track_token: u64,
        format_compatible: bool,
        ctx: &AnalysisContext<'_>,
    ) {
        if format_compatible {
            // GStreamer's position resets to 0 for the new track, but the
            // worker's timeline is continuous: the file starts where the
            // worker went on with it, which it reports when it opens it.
            let matched = self.staged_continuation_path.take().as_deref() == Some(path);
            let opened_at = self
                .staged_continuation_start
                .take()
                .filter(|(staged, _)| matched && staged == path);
            if let Some((_, start)) = opened_at {
                self.spectrogram_position_offset = start;
                self.provisional_continuation = None;
            } else {
                // Until it does, the outgoing track ends at its last position.
                self.spectrogram_position_offset += self.last_spectrogram_position;
                self.provisional_continuation = Some(path.to_path_buf());
            }

            if matched {
                profile_eprintln!(
                    "[analysis] handle_track_change: UpdateTrackToken (early continue matched) offset={:.2}",
                    self.spectrogram_position_offset,
                );
                let _ = ctx
                    .spectrogram_cmd_tx
                    .send(SpectrogramWorkerCommand::UpdateTrackToken { track_token });
            } else {
                profile_eprintln!(
                    "[analysis] handle_track_change: dispatching ContinueWithFile offset={:.2}",
                    self.spectrogram_position_offset,
                );
                let _ = ctx
                    .spectrogram_cmd_tx
                    .send(SpectrogramWorkerCommand::ContinueWithFile {
                        path: path.to_path_buf(),
                        track_token,
                    });
                self.worker_continuation = Some(path.to_path_buf());
            }
        } else {
            // Format changed, or not known yet — ContinueWithFile would be
            // rejected by the worker and fall back to NewTrack internally,
            // but the analysis would still have the accumulated offset,
            // sending the worker insane position updates past EOF.  Reset
            // and start fresh; the reset keeps the history on screen.
            self.clear_early_continuation(ctx);
            self.reset_position_offset();
            profile_eprintln!(
                "[analysis] handle_track_change: rolling gapless format mismatch → fresh NewTrack",
            );
            self.start_spectrogram_session(0.0, true, false, ctx);
        }
    }

    fn handle_track_change(
        &mut self,
        path: PathBuf,
        reset_spectrogram: bool,
        gapless: bool,
        track_token: u64,
        ctx: &AnalysisContext<'_>,
    ) {
        #[cfg(feature = "profiling-logs")]
        let track_change_started_at = std::time::Instant::now();

        self.suppress_next_spectrogram_position_update = false;
        // Another track's view follows its playhead.
        self.spectrogram_view_anchor = None;
        // A successor still being probed is not the one that follows now.
        self.pending_candidate = None;
        self.unconfirmed_continuation = None;
        self.worker_format_track = None;

        // Save previous compat params so the rolling gapless path can
        // detect incompatible transitions (e.g. 48 kHz/6ch → 44.1 kHz/2ch)
        // that would cause ContinueWithFile to fall back inside the worker.
        let prev_effective_rate = self.active_session_effective_rate;
        let prev_channel_count = self.active_session_channel_count;

        // A gapless successor's format was probed when it was staged, and a
        // track played again was probed before; the file helper probes it
        // again if the file has changed since. Otherwise the helper probes
        // it below, and the compatibility is not known yet.
        let cached = self.formats.get(&path);
        let format = match cached.map(|probed| probed.format) {
            // Read by the worker when it opened the file, or probed.
            Some(known @ TrackFormat::Known { .. }) => Some(known),
            cached_format => format_from_name(&path).or(cached_format),
        };
        if let Some(format) = format {
            self.apply_track_format(format);
        }
        // An early continuation was only sent for a compatible successor.
        let format_compatible = self.staged_continuation_path.as_deref() == Some(path.as_path())
            || match format {
                Some(TrackFormat::Known { .. }) => {
                    self.active_session_effective_rate == prev_effective_rate
                        && self.active_session_channel_count == prev_channel_count
                }
                // The worker finds the format when it opens the file, and
                // reports a continuation that does not fit, which then
                // starts afresh.
                Some(TrackFormat::Unknown) => true,
                None => false,
            };
        // Decided before the track's token and file are the new one's.
        let replayed_token = self.replayed_track_token(&path, gapless).map(|replayed| {
            if (1..=replayed).contains(&self.replay_origin_token) {
                self.replay_origin_token
            } else {
                replayed
            }
        });
        self.replay_origin_token = replayed_token.unwrap_or(track_token);

        self.active_track_token = track_token;
        ctx.waveform_decode_active_token
            .store(track_token, Ordering::Relaxed);
        self.active_track_path = Some(path.clone());
        // The length published of the outgoing track's file is not the
        // new track's: the centered window math reads a length only for
        // the active track's file, and treats it as unknown until the new
        // session's worker publishes after its file probe, instead of
        // sizing windows against the previous track's length. A probe of
        // the outgoing file that ends after this cannot change that.

        self.snapshot.waveform_peaks.clear();
        self.snapshot.waveform_coverage_seconds = 0.0;
        self.snapshot.waveform_complete = false;
        self.snapshot.waveform_ends_early = false;
        self.waveform_dirty = true;
        if reset_spectrogram {
            self.reset_spectrogram_state();
        }
        self.emit_snapshot(ctx.event_tx, true);

        if !self.spectrogram_active {
            self.last_spectrogram_position = 0.0;
            self.reset_position_offset();
        } else if gapless
            && !reset_spectrogram
            && self.display_mode == SpectrogramDisplayMode::Rolling
        {
            if format_compatible {
                self.unconfirmed_continuation =
                    Some((track_token, prev_effective_rate, prev_channel_count));
            }
            self.handle_rolling_gapless(&path, track_token, format_compatible, ctx);
        } else if gapless && !reset_spectrogram {
            self.handle_centered_gapless(&path, track_token, ctx);
        } else if let Some(replayed_token) = replayed_token {
            // The same file again from its start, as a double-click on the
            // playing row plays it: a session from its start decodes the
            // columns the view shows. They stay, handed over to the new
            // token, until the session replaces them, as a refill of the
            // view keeps them; a fresh session cleared them, and the view
            // drew the whole track again (a short track's, stretched to the
            // view, went black for two frames and filled from the left).
            self.clear_early_continuation(ctx);
            self.cancel_centered_staging();
            self.reset_position_offset();
            profile_eprintln!(
                "[analysis] handle_track_change: the same file again, columns of tokens {replayed_token} on kept",
            );
            self.refill_centered_spectrogram_handing_over(0.0, true, replayed_token, ctx);
        } else {
            // Non-gapless: cancel any stale staged continuation.
            self.clear_early_continuation(ctx);
            self.cancel_centered_staging();
            // Non-gapless: reset the offset since a new session starts
            // with fresh coordinates.
            self.reset_position_offset();
            // Start a fresh precomputed session. Emit a reset marker for
            // every non-gapless transition so the UI can distinguish a
            // true reset from a gapless handoff. Manual track changes clear
            // history; natural advances keep the already visible history.
            let emit_initial_reset = true;
            let clear_history_on_reset = reset_spectrogram;
            profile_eprintln!(
                "[analysis] handle_track_change: dispatching NewTrack from 0.0 emit_reset={emit_initial_reset} clear_history={clear_history_on_reset} gapless={gapless}",
            );
            self.start_spectrogram_session(0.0, emit_initial_reset, clear_history_on_reset, ctx);
        }

        // The outgoing position is needed above for rolling gapless offsets.
        // Subsequent settings/visibility restarts belong to the new track.
        self.last_spectrogram_position = 0.0;

        let probed_at = cached.and_then(|probed| probed.stamp);
        self.request_track_load(track_token, path, probed_at, ctx);

        profile_eprintln!(
            "[analysis] handle_track_change: completed in {:.2}ms",
            track_change_started_at.elapsed().as_secs_f64() * 1000.0,
        );
    }

    /// Centered mode gapless: show the pre-staged columns, if any, then
    /// start the worker from 0.  The new session continues the current
    /// generation: the outgoing session first publishes its decoded extent
    /// so Qt can shrink the old-track estimate in the short window before
    /// the new track's reset lands.  Without this, the centered-mode
    /// playhead stays pinned at center through the transition because the
    /// file-metadata estimate overshoots the true playback end by up to
    /// several seconds (especially visible at max zoom).
    fn handle_centered_gapless(
        &mut self,
        path: &Path,
        track_token: u64,
        ctx: &AnalysisContext<'_>,
    ) {
        self.clear_early_continuation(ctx);
        self.reset_position_offset();

        let staged = if self.staged_centered_path.as_deref() == Some(path) {
            self.take_staged_centered_chunks(track_token)
        } else {
            Vec::new()
        };
        self.cancel_centered_staging();

        // The staged chunks already perform the reset.  The worker
        // re-decodes from the beginning; its identical columns overwrite
        // staged data in the ring.
        let reset = staged.is_empty();
        profile_eprintln!(
            "[analysis] handle_track_change: centered gapless with {} staged chunks",
            staged.len(),
        );
        self.start_session(
            SessionStart {
                emit_initial_reset: reset,
                clear_history_on_reset: reset,
                continue_generation: true,
                handoff: SessionHandoff {
                    finalize_previous: true,
                    prelude: staged,
                    ..SessionHandoff::default()
                },
                ..SessionStart::default()
            },
            ctx,
        );
    }

    /// Use a format the file helper found for the active track.
    fn apply_track_format(&mut self, format: TrackFormat) {
        let TrackFormat::Known {
            sample_rate,
            channels,
        } = format
        else {
            return;
        };
        self.active_session_effective_rate = sample_rate;
        self.active_session_channel_count = match self.spectrogram_view_mode {
            SpectrogramViewMode::Downmix => 1,
            SpectrogramViewMode::PerChannel => channels,
        };
    }

    /// Ask the file helper for the new track's stamp, its saved waveform,
    /// and its format unless the file still has `probed_at`. The waveform is
    /// decoded when the helper has none.
    fn request_track_load(
        &mut self,
        track_token: u64,
        path: PathBuf,
        probed_at: Option<WaveformSourceStamp>,
        ctx: &AnalysisContext<'_>,
    ) {
        self.pending_track_load = Some(track_token);
        let request = TrackIoRequest::LoadTrack {
            track_token,
            path,
            probed_at,
        };
        if self.track_io_lost || self.track_io.send(request).is_err() {
            self.handle_track_io_lost(ctx);
        }
    }

    fn handle_track_io_reply(&mut self, reply: TrackIoReply, ctx: &AnalysisContext<'_>) {
        match reply {
            TrackIoReply::TrackLoaded {
                track_token,
                stamp,
                format,
                peaks,
            } => self.handle_track_loaded(track_token, stamp, format, peaks, ctx),
            TrackIoReply::CandidateProbed {
                request,
                stamp,
                format,
            } => self.handle_candidate_probed(request, stamp, format, ctx),
        }
    }

    fn handle_track_loaded(
        &mut self,
        track_token: u64,
        stamp: Option<WaveformSourceStamp>,
        format: Option<TrackFormat>,
        peaks: Option<Vec<f32>>,
        ctx: &AnalysisContext<'_>,
    ) {
        if self.pending_track_load != Some(track_token) || track_token != self.active_track_token {
            return;
        }
        self.pending_track_load = None;
        // The path may have been renamed since the helper read it.
        let Some(path) = self.active_track_path.clone() else {
            return;
        };
        // The format the worker reported is the one it decodes.
        let format = format.filter(|_| self.worker_format_track != Some(track_token));
        if let Some(format) = format {
            self.formats.insert(path.clone(), format, stamp);
            self.apply_track_format(format);
        }
        if let Some((_, rate, channels)) = self.unconfirmed_continuation.take() {
            if (
                self.active_session_effective_rate,
                self.active_session_channel_count,
            ) != (rate, channels)
            {
                // The file changed after its format was read, and does not
                // fit the continued timeline: what the worker decodes of it
                // there is stale.
                self.restart_changed_format(false, ctx);
            }
        }
        if let Some(peaks) = peaks {
            self.snapshot.waveform_peaks = peaks;
            self.snapshot.waveform_coverage_seconds = 0.0;
            self.snapshot.waveform_complete = true;
            self.waveform_dirty = true;
            self.emit_snapshot(ctx.event_tx, true);
            // The decode worker drops what it built for the last track.
            let _ = ctx.waveform_job_tx.send(WaveformDecodeJob {
                track_token,
                path,
                decode: false,
            });
            return;
        }
        let _ = ctx.waveform_job_tx.send(WaveformDecodeJob {
            track_token,
            path,
            decode: true,
        });
    }

    /// The file helper has stopped: tracks play on without saved
    /// waveforms or probes, and the user is told once.
    fn handle_track_io_lost(&mut self, ctx: &AnalysisContext<'_>) {
        if !self.track_io_lost {
            self.track_io_lost = true;
            let message = "Saved waveforms are unavailable because the analysis file \
                           worker stopped. Restart Ferrous to use them again.";
            // Recent Issues logs it; it is logged here only if it cannot
            // get there.
            if ctx
                .event_tx
                .send(AnalysisEvent::WorkerFailed(message.to_string()))
                .is_err()
            {
                eprintln!("[ferrous] [analysis] error: {message}");
            }
        }
        self.pending_candidate = None;
        // Decode the waveform of a track whose load is lost.
        if let (Some(track_token), Some(path)) = (
            self.pending_track_load.take(),
            self.active_track_path.clone(),
        ) {
            if track_token == self.active_track_token {
                let _ = ctx.waveform_job_tx.send(WaveformDecodeJob {
                    track_token,
                    path,
                    decode: true,
                });
            }
        }
    }

    /// A rolling continuation's file does not fit the worker's timeline:
    /// the worker starts it afresh, so the position offset would send it
    /// past the end.  Start a session at the playback position, without
    /// the offset; its reset keeps the history shown.
    ///
    /// The session continues the generation of one that has ended
    /// (`continue_generation`), so that the columns the UI has not taken
    /// of it yet, up to the outgoing track's end, stay its history.
    fn restart_changed_format(&mut self, continue_generation: bool, ctx: &AnalysisContext<'_>) {
        self.clear_early_continuation(ctx);
        self.reset_position_offset();
        let position = self.last_spectrogram_position;
        self.start_session(
            SessionStart {
                start_seconds: position,
                target_position_seconds: position,
                emit_initial_reset: true,
                clear_history_on_reset: false,
                continue_generation,
                ..SessionStart::default()
            },
            ctx,
        );
    }

    /// The worker went on with `path` at `start` seconds of its timeline:
    /// position 0 of the file is there. A track switch to it, before or
    /// after, offsets the file's positions by that.
    fn continuation_opened(&mut self, path: &Path, start: f64) {
        if self.provisional_continuation.as_deref() == Some(path) {
            profile_eprintln!(
                "[analysis] continuation opened at {start:.2}, offset was {:.2}",
                self.spectrogram_position_offset,
            );
            self.provisional_continuation = None;
            self.spectrogram_position_offset = start;
        } else if self.staged_continuation_path.as_deref() == Some(path) {
            self.staged_continuation_start = Some((path.to_path_buf(), start));
        }
    }

    fn handle_session_report(&mut self, report: SessionReport, ctx: &AnalysisContext<'_>) {
        // A newer session supersedes what an older one reports.
        if report.generation() != ctx.spectrogram_decode_generation.load(Ordering::Relaxed) {
            return;
        }
        match report {
            SessionReport::Opened {
                track_token,
                path,
                stamp,
                format,
                continued_at,
                ..
            } => {
                if let Some(start) = continued_at {
                    self.continuation_opened(&path, start);
                }
                if self.worker_continuation.as_ref() == Some(&path) {
                    self.worker_continuation = None;
                }
                self.worker_file = Some(path.clone());
                let active = track_token == self.active_track_token
                    && self.active_track_path.as_deref() == Some(path.as_path());
                self.formats.insert(path, format, stamp);
                if active {
                    // The worker decodes the file: a continued timeline it
                    // accepted fits, so the helper's reply need not confirm it.
                    self.worker_format_track = Some(track_token);
                    self.unconfirmed_continuation = None;
                    self.apply_track_format(format);
                }
            }
            SessionReport::Repositioned { start_seconds, .. } => {
                self.spectrogram_session_start = start_seconds;
            }
            SessionReport::Ended { .. } => {
                // No session decodes anything now, so a seek starts one.
                self.worker_file = None;
                self.worker_continuation = None;
            }
            SessionReport::ContinuationRejected {
                path,
                stamp,
                format,
                ..
            } => {
                if let Some(format) = format {
                    self.formats.insert(path.clone(), format, stamp);
                }
                // The worker stays with the file it decodes.
                if self.worker_continuation.as_ref() == Some(&path) {
                    self.worker_continuation = None;
                }
                if self.staged_continuation_path.as_deref() == Some(path.as_path()) {
                    // Rejected before the switch, which judges the format
                    // again.
                    self.staged_continuation_path = None;
                    self.staged_continuation_start = None;
                } else if self.active_track_path.as_deref() == Some(path.as_path())
                    && self.display_mode == SpectrogramDisplayMode::Rolling
                {
                    if let Some(format) = format {
                        self.worker_format_track = Some(self.active_track_token);
                        self.apply_track_format(format);
                    }
                    // A session that rejects the track playing now ends,
                    // which the worker reports first, and sends nothing
                    // after the outgoing track's end. One still parked at
                    // that end rejected it before the switch reached it,
                    // and the restart supersedes it.
                    let ended = self.worker_file.is_none();
                    self.restart_changed_format(ended, ctx);
                }
            }
            SessionReport::Failed {
                track_token,
                path,
                error,
                ..
            } => {
                // The session ended; `Ended` follows, and the user may see
                // the error first.
                self.worker_file = None;
                self.worker_continuation = None;
                if track_token != self.active_track_token {
                    return;
                }
                let name = path
                    .file_name()
                    .map_or_else(|| path.to_string_lossy(), |name| name.to_string_lossy());
                let message = format!("The spectrogram cannot show {name}: {error}.");
                let _ = ctx.event_tx.send(AnalysisEvent::WorkerFailed(message));
            }
        }
    }

    fn start_spectrogram_session(
        &mut self,
        start_seconds: f64,
        emit_initial_reset: bool,
        clear_history_on_reset: bool,
        ctx: &AnalysisContext<'_>,
    ) {
        self.start_spectrogram_session_with_target(
            start_seconds,
            start_seconds,
            emit_initial_reset,
            clear_history_on_reset,
            ctx,
        );
    }

    fn start_spectrogram_session_with_target(
        &mut self,
        start_seconds: f64,
        target_position_seconds: f64,
        emit_initial_reset: bool,
        clear_history_on_reset: bool,
        ctx: &AnalysisContext<'_>,
    ) {
        self.start_session(
            SessionStart {
                start_seconds,
                target_position_seconds,
                emit_initial_reset,
                clear_history_on_reset,
                ..SessionStart::default()
            },
            ctx,
        );
    }

    /// Start a worker session for the active track. This thread is the only
    /// one that creates generations; a new one makes everything decoded for
    /// the previous session stale.
    fn start_session(&mut self, start: SessionStart, ctx: &AnalysisContext<'_>) {
        if !self.spectrogram_active {
            return;
        }
        let Some(path) = self.active_track_path.clone() else {
            profile_eprintln!(
                "[analysis] start_spectrogram_session: no active_track_path, skipping"
            );
            return;
        };
        // NewTrack starts a fresh worker timeline. Any rolling-mode gapless
        // offset must be cleared first, otherwise the next PositionUpdate is
        // re-adjusted into the old continuous coordinate space and the worker
        // seeks far forward immediately after the restart.
        self.reset_position_offset();
        self.unconfirmed_continuation = None;
        // The worker takes the session's commands in order: from here on
        // they reach a session of the active track.
        self.worker_file = Some(path.clone());
        self.worker_continuation = None;
        self.spectrogram_session_start = start.start_seconds;
        self.spectrogram_session_moved = self.spectrogram_view_anchor.is_some();
        self.spectrogram_session_widget_width = self.spectrogram_widget_width;
        self.spectrogram_session_margin = self.centered_margin_seconds();
        let generation = ctx.spectrogram_decode_generation.load(Ordering::Relaxed);
        // Generation 0 belongs to no session, so a first session always
        // takes a new one.
        let generation = if start.continue_generation && generation != 0 {
            generation
        } else {
            ctx.spectrogram_decode_generation
                .fetch_add(1, Ordering::Relaxed)
                + 1
        };
        let mut handoff = start.handoff;
        for chunk in &mut handoff.prelude {
            chunk.generation = generation;
            chunk.widget_width = self.spectrogram_session_widget_width;
        }
        let _ = ctx
            .spectrogram_cmd_tx
            .send(SpectrogramWorkerCommand::NewTrack {
                track_token: self.active_track_token,
                generation,
                path,
                fft_size: self.fft_size,
                frequency_cap: self.frequency_cap,
                zoom_level: self.zoom_level,
                widget_width: self.spectrogram_session_widget_width,
                channel_count: self.active_session_channel_count.max(1),
                start_seconds: start.start_seconds,
                target_position_seconds: start.target_position_seconds,
                view_anchor: self.spectrogram_view_anchor,
                emit_initial_reset: start.emit_initial_reset,
                clear_history_on_reset: start.clear_history_on_reset,
                view_mode: self.spectrogram_view_mode,
                display_mode: self.display_mode,
                handoff,
            });
    }

    /// Model the Qt centered display's visible left edge (seconds) for a
    /// playhead at `position_seconds`, in a view `width` pixels wide at the
    /// current zoom.
    ///
    /// The display centers the window on the playhead, but two clamps can
    /// pull the left edge further back than half a window:
    ///
    /// - Full-track lock: when the visible window covers >= 90% of the
    ///   columns decoded of the track, Qt pins the display to the full
    ///   track extent (left edge at 0).
    /// - EOF detach: once the remaining tail is shorter than half a
    ///   window, the right edge clamps to the decoded end and the left
    ///   edge sits a full window behind the track end.
    ///
    /// Both are reckoned in the session's columns, as Qt reckons them, by
    /// the end a session decodes the track's published frames to (see
    /// [`centered_view::decoded_end_column`]). Until a session has
    /// published them, for a file that does not tell them, or for frames
    /// at another rate than the session's, the end is unknown and the view
    /// stays centered. See [`CenteredView`], which is tested against the
    /// same cases as the Qt display.
    ///
    /// Decode windows must cover this edge or the zoomed-out view shows
    /// black to the left of the decoded content near the track end.
    fn centered_visible_left_edge_seconds(
        &self,
        position_seconds: f64,
        width: u32,
        ctx: &AnalysisContext<'_>,
    ) -> f64 {
        let rate = self.current_session_rate();
        if rate == 0 {
            // No rate to reckon columns by: the fallback margin's window.
            let window = self.centered_margin_seconds() - centered_view::WARMUP_SECONDS;
            return (position_seconds - window * 0.5).max(0.0);
        }
        let end = self
            .active_track_path
            .as_deref()
            .and_then(|path| ctx.spectrogram_track_length.frames_of(path, rate))
            .map(|frames| {
                centered_view::decoded_end_column(frames, self.fft_size, self.zoom_level, rate)
            });
        CenteredView::new(width, self.zoom_level, rate, end).left_edge_seconds(position_seconds)
    }

    /// Start position (seconds) for a centered-mode spectrogram session
    /// restart.  Covers the worst-case visible left edge (see
    /// [`Self::centered_visible_left_edge_seconds`]) plus the STFT warmup
    /// buffer, so playback from the restart position all the way to EOF
    /// never exposes undecoded black at the left of the viewport.
    fn spectrogram_restart_start_seconds(
        &self,
        position_seconds: f64,
        ctx: &AnalysisContext<'_>,
    ) -> f64 {
        if self.display_mode != SpectrogramDisplayMode::Centered {
            return position_seconds;
        }
        (self.centered_visible_left_edge_seconds(
            position_seconds,
            self.spectrogram_widget_width,
            ctx,
        ) - centered_view::WARMUP_SECONDS)
            .max(0.0)
    }

    /// The rate of the session's audio: the live session's, or playback's
    /// until a session has reported one; 0 if neither is known.
    fn current_session_rate(&self) -> u32 {
        if self.active_session_effective_rate > 0 {
            self.active_session_effective_rate
        } else {
            self.snapshot.sample_rate_hz
        }
    }

    fn effective_hop_for_current_zoom(&self) -> Option<usize> {
        let rate = self.current_session_rate();
        (rate > 0).then(|| column_hop::column_hop(rate, self.zoom_level))
    }

    fn current_centered_cols_per_second(&self) -> Option<f64> {
        let effective_hop = self.effective_hop_for_current_zoom()?;
        #[allow(clippy::cast_precision_loss)]
        let cols_per_second = f64::from(self.current_session_rate()) / effective_hop as f64;
        Some(cols_per_second)
    }

    fn centered_ring_capacity_columns(&self) -> Option<u64> {
        self.current_centered_cols_per_second()?;
        let config = retention::SpectrogramBufferConfig {
            width: self.spectrogram_session_widget_width,
            sample_rate: self.current_session_rate(),
            hop: u32::try_from(self.effective_hop_for_current_zoom()?).ok()?,
            bins: u32::try_from(frequency_cap::shown_bins(
                self.fft_size,
                self.current_session_rate(),
                self.frequency_cap,
            ))
            .ok()?,
            channels: u32::try_from(self.active_session_channel_count.max(1)).ok()?,
            zoom: f64::from(self.zoom_level),
            centered: true,
        };
        Some(config.limits(retention::lookahead_seconds()).capacity)
    }

    fn centered_retained_start_seconds(&self, ctx: &AnalysisContext<'_>) -> f64 {
        if let (Some(cols_per_second), Some(ring_capacity)) = (
            self.current_centered_cols_per_second(),
            self.centered_ring_capacity_columns(),
        ) {
            let produced = ctx
                .spectrogram_decode_columns_produced
                .load(Ordering::Relaxed);
            let oldest_retained_col = produced.saturating_sub(ring_capacity);
            // Column-to-seconds conversion only needs approximate
            // floating-point precision for seek-window comparisons.
            #[allow(clippy::cast_precision_loss)]
            let oldest_retained_seconds = oldest_retained_col as f64 / cols_per_second;
            oldest_retained_seconds.max(self.spectrogram_session_start)
        } else {
            self.spectrogram_session_start
        }
    }

    /// Where the columns of the active track that the UI's ring holds from
    /// `start_seconds` on end, in seconds: what the live session has
    /// decoded from where it started, as far as the ring keeps it. `None`
    /// when the ring lacks the column at `start_seconds`, or the rate is not
    /// known yet. The worker counts a chunk once it has sent it, so the end
    /// may lack the chunk it sent last, which the session then decodes
    /// again first, but never has a column the ring lacks.
    fn centered_ring_end_seconds(
        &self,
        start_seconds: f64,
        ctx: &AnalysisContext<'_>,
    ) -> Option<f64> {
        let cols_per_second = self.current_centered_cols_per_second()?;
        let produced = ctx
            .spectrogram_decode_columns_produced
            .load(Ordering::Relaxed);
        // Column-to-seconds conversion only needs approximate
        // floating-point precision: the session puts it on its grid.
        #[allow(clippy::cast_precision_loss)]
        let end_seconds = produced as f64 / cols_per_second;
        (self.centered_retained_start_seconds(ctx) <= start_seconds && start_seconds < end_seconds)
            .then_some(end_seconds)
    }

    /// Compute the pre-decode margin for centered mode: how many seconds
    /// before the playhead to start decoding.  Based on the actual widget
    /// width, sample rate, zoom level, plus a small buffer.
    fn centered_margin_seconds(&self) -> f64 {
        let rate = self.current_session_rate();
        if rate > 0 {
            // The view as wide as it is now. A seek judges the live
            // session's window by the larger of this and the margin the
            // session decodes for (`spectrogram_session_margin`).
            let width = self.spectrogram_widget_width;
            // Full screen width in seconds plus 2 s for STFT warmup.
            // A full width (not half) is needed because near the end of
            // a track the playhead detaches from center and moves right,
            // making the visible left edge up to one full screen width
            // behind the playhead position.
            centered_view::window_seconds(width, self.zoom_level, rate)
                + centered_view::WARMUP_SECONDS
        } else {
            // No rate info yet (first track load) — use generous fallback.
            30.0
        }
    }

    fn update_spectrogram_position(&mut self, position_seconds: f64, ctx: &AnalysisContext<'_>) {
        self.last_spectrogram_position = position_seconds;
        if !self.spectrogram_active {
            return;
        }
        if self.suppress_next_spectrogram_position_update {
            self.suppress_next_spectrogram_position_update = false;
            return;
        }
        let adjusted = position_seconds + self.spectrogram_position_offset;
        let _ = ctx
            .spectrogram_cmd_tx
            .send(SpectrogramWorkerCommand::PositionUpdate {
                position_seconds: adjusted,
            });
    }

    fn seek_spectrogram_position(&mut self, position_seconds: f64, ctx: &AnalysisContext<'_>) {
        // The worker may decode a file other than the one the seek is in:
        // the staged successor, which it goes on with before the switch, or
        // the outgoing track, before it reaches the successor playback has
        // switched to.
        let continuation_unsettled = self.staged_continuation_path.is_some()
            || self.provisional_continuation.is_some()
            || self.worker_may_decode_another_file();
        let keeps_columns = self.ring_holds_the_tracks_own_columns();
        self.reset_position_offset();
        self.unconfirmed_continuation = None;
        self.last_spectrogram_position = position_seconds;
        if !self.spectrogram_active {
            return;
        }

        if self.display_mode == SpectrogramDisplayMode::Centered {
            if self.centered_session_reaches(
                self.spectrogram_view_position(),
                continuation_unsettled,
                ctx,
            ) {
                // A seek, not a position: a position the session has not
                // decoded up to yet would have it decode every column
                // before the playhead's. A view the user moved stays
                // where it is, and the session judges by it.
                let _ = ctx
                    .spectrogram_cmd_tx
                    .send(SpectrogramWorkerCommand::Seek { position_seconds });
            } else {
                // Seek outside decoded window: restart the session around
                // the view (see refill_centered_spectrogram).
                self.clear_early_continuation(ctx);
                self.refill_centered_spectrogram(
                    self.last_spectrogram_position,
                    keeps_columns,
                    ctx,
                );
            }
        } else if ctx.event_tx.spectral_backpressured() || continuation_unsettled {
            // The worker is waiting to hand over columns decoded before the
            // seek, so a Seek would reach it, and its reset the UI, only
            // after they drain.  A new session at the target makes them
            // stale instead, and opens the file the seek is in.  Like the
            // Seek's reset, its reset keeps the history on screen: rolling
            // history is what has played.
            self.clear_early_continuation(ctx);
            self.start_spectrogram_session(position_seconds, true, false, ctx);
        } else {
            // Rolling mode: an explicit seek breaks the continuous gapless
            // timeline.  Send a Seek command (existing behavior).
            let _ = ctx
                .spectrogram_cmd_tx
                .send(SpectrogramWorkerCommand::Seek { position_seconds });
        }
    }

    /// Whether the live session can show a centered view centred on
    /// `view_seconds` by seeking itself, rather than being restarted: the
    /// view is inside the window the session decodes and its left edge is
    /// in what the UI's ring still holds. The window extends from the
    /// session start for approximately 2× the visible screen width plus
    /// lookahead (~10 s). If the view is inside, the session takes it: it
    /// keeps its columns when what it has decoded covers the view, and
    /// otherwise seeks to the view itself, without a restart. Only the
    /// worker knows what it has decoded so far, which after a recent
    /// restart can be far less than the window.
    ///
    /// The window uses the larger of the current margin and the session's
    /// original margin. The widget width can change between session start
    /// and seek (e.g. fullscreen toggle), which changes
    /// `centered_margin_seconds()`. Using only the current margin would
    /// flag seeks within the decoded extent as "outside window" after width
    /// shrinks, causing unnecessary session restarts and data loss.
    ///
    /// A worker that may still decode another file (`continuation_unsettled`)
    /// would seek in it: after a rolling switch the view left for centered
    /// before the worker reached the successor, or after a continuation the
    /// worker went on with before playback dropped it, as a stop near the
    /// end of a track does. So would one on a continued timeline, whose
    /// positions are offset from the track's.
    fn centered_session_reaches(
        &self,
        view_seconds: f64,
        continuation_unsettled: bool,
        ctx: &AnalysisContext<'_>,
    ) -> bool {
        let current_margin = self.centered_margin_seconds();
        let margin = current_margin.max(self.spectrogram_session_margin);
        let window_seconds = margin * 2.0 + 10.0;
        let window_start = self.spectrogram_session_start;
        let window_end = window_start + window_seconds;

        // Model the Qt display's visible left edge (full-track lock / EOF
        // detach aware) rather than assuming the view stays centered: near
        // the track end the left edge sits up to a full window behind the
        // view's middle, and at deep zoom-out the display pins to the track
        // start. Checking against that edge keeps seeks near EOF from
        // reusing a window that would render black on its left. The view
        // as wide as the session's or the pane's, whichever is wider, as
        // the margin is.
        let visible_left = self.centered_visible_left_edge_seconds(
            view_seconds,
            self.spectrogram_widget_width
                .max(self.spectrogram_session_widget_width),
            ctx,
        );
        let retained_window_start = self.centered_retained_start_seconds(ctx);
        !continuation_unsettled
            && self.spectrogram_position_offset == 0.0
            && visible_left >= retained_window_start
            && view_seconds <= window_end
    }

    /// Where the centered view is centred: on the anchor of a view the user
    /// moved away from the playhead, and else on the playhead. Sessions
    /// decode around it.
    fn spectrogram_view_position(&self) -> f64 {
        self.spectrogram_view_anchor
            .unwrap_or(self.last_spectrogram_position)
    }

    /// The centered view stays centred on `center_seconds` of the active
    /// track, or follows the playhead again (`None`): the session keeps its
    /// columns, decodes on into the view, or seeks to it when the view is
    /// within its window, and is restarted around it otherwise, as for a
    /// seek. Rolling views always follow the playhead.
    fn set_spectrogram_view_anchor(
        &mut self,
        center_seconds: Option<f64>,
        ctx: &AnalysisContext<'_>,
    ) {
        let anchor = center_seconds
            .filter(|seconds| seconds.is_finite())
            .map(|seconds| seconds.max(0.0))
            .filter(|_| self.display_mode == SpectrogramDisplayMode::Centered);
        if anchor == self.spectrogram_view_anchor {
            return;
        }
        self.spectrogram_view_anchor = anchor;
        if !self.spectrogram_active || self.active_track_path.is_none() {
            // The next session starts around it.
            return;
        }
        let continuation_unsettled = self.staged_continuation_path.is_some()
            || self.provisional_continuation.is_some()
            || self.worker_may_decode_another_file();
        // A worker waiting to hand over columns would read the anchor, and
        // its seek's reset reach the UI, only after they drain: a new
        // session makes them stale instead.
        if !ctx.event_tx.spectral_backpressured()
            && self.centered_session_reaches(
                self.spectrogram_view_position(),
                continuation_unsettled,
                ctx,
            )
        {
            self.spectrogram_session_moved |= anchor.is_some();
            let _ = ctx
                .spectrogram_cmd_tx
                .send(SpectrogramWorkerCommand::SetViewAnchor {
                    anchor_seconds: anchor,
                });
        } else {
            let keeps_columns = self.ring_holds_the_tracks_own_columns();
            self.clear_early_continuation(ctx);
            self.cancel_centered_staging();
            self.refill_centered_spectrogram(self.last_spectrogram_position, keeps_columns, ctx);
        }
    }

    /// Whether the worker may decode a file other than the active track, or
    /// nothing: one it reported it went on with, a continuation it was
    /// handed and may have taken, or no file once its session ended. A seek
    /// in the active track cannot reach it there.
    fn worker_may_decode_another_file(&self) -> bool {
        let active = self.active_track_path.as_ref();
        self.worker_file.as_ref() != active
            || self
                .worker_continuation
                .as_ref()
                .is_some_and(|path| Some(path) != active)
    }

    /// Whether the columns the UI's ring holds of the active track are its
    /// own: on the track's column grid, of no other file. A session of the
    /// track with the same settings decodes the same columns. Not so on a
    /// continued timeline, whose columns are counted from an earlier
    /// file's start, nor while the worker may decode a successor, whose
    /// columns can come under the active track's token.
    fn ring_holds_the_tracks_own_columns(&self) -> bool {
        self.spectrogram_position_offset == 0.0
            && self.provisional_continuation.is_none()
            && self.staged_continuation_path.is_none()
            && self.worker_continuation.is_none()
            && self
                .worker_file
                .as_ref()
                .is_none_or(|file| Some(file) == self.active_track_path.as_ref())
    }

    /// Restart the session for the centered view with the playhead at
    /// `position_seconds`: around the playhead, or where the user moved the
    /// view.
    ///
    /// With `keeps_columns`, the ring's columns are the track's own (see
    /// [`Self::ring_holds_the_tracks_own_columns`]) and the new session
    /// decodes the same ones: its resets do not clear the history, and the
    /// UI keeps the columns the new session's window covers until the
    /// session replaces them, so that refills in quick succession, as a
    /// pan makes, do not blank what an earlier one drew. Otherwise the
    /// ring is cleared.
    fn refill_centered_spectrogram(
        &mut self,
        position_seconds: f64,
        keeps_columns: bool,
        ctx: &AnalysisContext<'_>,
    ) {
        self.refill_centered_spectrogram_handing_over(position_seconds, keeps_columns, 0, ctx);
    }

    /// The track whose columns a change to `path` that is not `gapless`
    /// shows again, by its token: the active track's, when `path` is its
    /// file played again from its start, in a centered view whose ring holds
    /// the track's own columns (see
    /// [`Self::ring_holds_the_tracks_own_columns`]). A session of the same
    /// file and settings decodes the same columns. A rolling view's history
    /// is what has played, which starts again.
    fn replayed_track_token(&self, path: &Path, gapless: bool) -> Option<u64> {
        (!gapless
            && self.spectrogram_active
            && self.display_mode == SpectrogramDisplayMode::Centered
            && self.active_track_token != 0
            && self.active_track_path.as_deref() == Some(path)
            && self.ring_holds_the_tracks_own_columns())
        .then_some(self.active_track_token)
    }

    /// [`Self::refill_centered_spectrogram`], after the columns of the
    /// plays of the same file from `replaced_token` on, before the active
    /// track's, are handed over to the active track (0: none): the worker
    /// sends the hand-over first, so that the UI keys them to its token
    /// before the refill's reset, which keeps them.
    fn refill_centered_spectrogram_handing_over(
        &mut self,
        position_seconds: f64,
        keeps_columns: bool,
        replaced_token: u64,
        ctx: &AnalysisContext<'_>,
    ) {
        let channel_count =
            u8::try_from(self.active_session_channel_count.max(1)).unwrap_or(u8::MAX);
        let hand_over = (replaced_token != 0).then(|| PrecomputedSpectrogramChunk {
            track_token: self.active_track_token,
            generation: 0,
            columns_u8: Vec::new(),
            bins_per_column: 0,
            column_count: 0,
            channel_count,
            start_column_index: 0,
            total_columns_estimate: 0,
            sample_rate_hz: 0,
            hop_size: 0,
            fft_size: 0,
            coverage_seconds: 0.0,
            complete: false,
            buffer_reset: false,
            clear_history: false,
            column_placement: ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: replaced_token,
        });
        // The analysis thread's reset, which reaches the UI before the
        // worker opens the file: it ends the old session's columns there at
        // once, before the next render frame, and clears the ring unless
        // the ring keeps its columns.
        let clear_ring = PrecomputedSpectrogramChunk {
            track_token: self.active_track_token,
            generation: 0,
            columns_u8: Vec::new(),
            bins_per_column: 0,
            column_count: 0,
            channel_count,
            start_column_index: 0,
            total_columns_estimate: 0,
            sample_rate_hz: 0,
            hop_size: 0,
            fft_size: 0,
            coverage_seconds: 0.0,
            complete: false,
            buffer_reset: true,
            clear_history: !keeps_columns,
            column_placement: ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        };
        let view_seconds = self.spectrogram_view_anchor.unwrap_or(position_seconds);
        let start = self.spectrogram_restart_start_seconds(view_seconds, ctx);
        // A moved view's session decodes the columns the ring lacks first.
        // Not when the spectral stream is full: the chunks waiting there,
        // which the frontier counts, are of a session the new one makes
        // stale, and never reach the ring.
        let ring_end_seconds = if keeps_columns
            && self.spectrogram_view_anchor.is_some()
            && !ctx.event_tx.spectral_backpressured()
        {
            self.centered_ring_end_seconds(start, ctx)
        } else {
            None
        };
        self.start_session(
            SessionStart {
                start_seconds: start,
                target_position_seconds: position_seconds,
                emit_initial_reset: true,
                clear_history_on_reset: !keeps_columns,
                handoff: SessionHandoff {
                    prelude: hand_over.into_iter().chain([clear_ring]).collect(),
                    ring_end_seconds,
                    ..SessionHandoff::default()
                },
                ..SessionStart::default()
            },
            ctx,
        );
        // Suppress the next PositionUpdate to prevent a race: the
        // playback snapshot may send a PositionUpdate at the new
        // position before the worker processes our NewTrack.
        self.suppress_next_spectrogram_position_update = true;
    }

    fn handle_waveform_progress(
        &mut self,
        track_token: u64,
        update: WaveformUpdate,
        event_tx: &dyn AnalysisEventOutput,
    ) {
        let WaveformUpdate {
            peaks,
            coverage_seconds,
            complete,
            done,
            ends_early,
            source,
        } = update;
        if track_token != self.active_track_token {
            return;
        }
        if peaks.is_empty() {
            if done {
                self.publish_empty_overview(event_tx);
            }
            return;
        }
        if done && !complete && ends_early.is_none() {
            log_truncated_overview(self.active_track_path.as_deref(), coverage_seconds);
        }

        self.snapshot.waveform_peaks = peaks;
        // A file cut off: the waveform's coverage is the cut, where the
        // file's timeline ends.
        self.snapshot.waveform_coverage_seconds =
            ends_early.map_or(coverage_seconds, |cut| cut.seconds());
        self.snapshot.waveform_complete = complete;
        self.snapshot.waveform_ends_early = ends_early.is_some();
        if let (Some(cut), Some(path)) = (ends_early, self.active_track_path.as_deref()) {
            let _ = event_tx.send(AnalysisEvent::FileEndsEarly {
                path: path.to_path_buf(),
                message: ends_early_message(path, cut.frames, cut.seconds()),
            });
        }
        // A decode stopped by an error shows what it covered, and the next
        // play decodes the file again.
        if done && complete {
            self.save_active_waveform(source);
        }
        self.waveform_dirty = true;
        if done || self.snapshot.waveform_peaks.len() >= MIN_PREVIEW_PEAKS {
            self.emit_snapshot(event_tx, true);
        }
    }

    /// Publishes the overview of a decode that ended with no audio, as of a
    /// file the overview's decoders cannot read: whole and empty, so that
    /// the plot waits for it no more (#776). It is not saved, and the next
    /// play decodes the file again.
    fn publish_empty_overview(&mut self, event_tx: &dyn AnalysisEventOutput) {
        log_empty_overview(self.active_track_path.as_deref());
        self.snapshot.waveform_peaks.clear();
        self.snapshot.waveform_coverage_seconds = 0.0;
        self.snapshot.waveform_complete = true;
        self.snapshot.waveform_ends_early = false;
        self.waveform_dirty = true;
        self.emit_snapshot(event_tx, true);
    }

    /// Saves the waveform decoded from the file of stamp `source`: the file
    /// at the track's path may have been another when the track was loaded,
    /// as when a swap came between.
    fn save_active_waveform(&self, source: Option<WaveformSourceStamp>) {
        let Some(path) = self.active_track_path.clone() else {
            return;
        };
        let _ = self.track_io.send(TrackIoRequest::SaveWaveform {
            path,
            stamp: source,
            peaks: self.snapshot.waveform_peaks.clone(),
            coverage_seconds: self.snapshot.waveform_coverage_seconds,
        });
    }

    fn reset_spectrogram_state(&mut self) {
        self.pending_channels.clear();
        self.suppress_next_spectrogram_position_update = false;
    }

    fn emit_snapshot(&mut self, event_tx: &dyn AnalysisEventOutput, force: bool) {
        self.snapshot.track_token = self.active_track_token;
        emit_snapshot(
            event_tx,
            &self.snapshot,
            &mut self.pending_channels,
            &mut self.waveform_dirty,
            &mut self.last_emit,
            force,
        );
    }
}

fn spawn_waveform_decode_worker(
    waveform_job_rx: Receiver<WaveformDecodeJob>,
    waveform_tx: Sender<AnalysisCommand>,
    waveform_decode_active_token: Arc<AtomicU64>,
    closed: Arc<AtomicBool>,
) -> Option<JoinableThread> {
    crate::worker_thread::spawn_worker("ferrous-waveform-decode", move || {
        crate::worker_thread::lower_current_thread_priority();
        while let Ok(mut job) = waveform_job_rx.recv() {
            while let Ok(next_job) = waveform_job_rx.try_recv() {
                job = next_job;
            }
            // What the detail service holds of another track, and nothing
            // reads, is no longer needed: such as what the last decode
            // built for it, if no session took it.
            waveform_service::track_changed(&job.path);
            if !job.decode {
                continue;
            }
            let track_token = job.track_token;
            let superseded = || {
                closed.load(Ordering::Relaxed)
                    || waveform_decode_active_token.load(Ordering::Relaxed) != track_token
            };
            decode_overview_job(
                &job.path,
                &superseded,
                |update| {
                    let _ = waveform_tx.send(AnalysisCommand::WaveformProgress {
                        track_token,
                        update,
                    });
                },
                waveform_service::offer_prefill,
            );
        }
    })
}

/// Decode the overview of the file at `path` for a track, and `send` its
/// updates until it is `superseded`. A decode that reached the end of the
/// file, for a track not superseded by then, also builds the coarse
/// summaries of the waveform detail service and `offer`s them, before it
/// sends its last update: a whole-track window asked for once the overview
/// is complete finds them.
fn decode_overview_job(
    path: &Path,
    superseded: &dyn Fn() -> bool,
    mut send: impl FnMut(WaveformUpdate),
    offer: impl FnOnce(waveform_prefill::CoarsePrefill),
) {
    let source = Cell::new(None);
    let mut offer = Some(offer);
    // A track superseded after this check has its summaries dropped by the
    // next job, which the next track sends.
    let mut sink = |prefill| {
        if let Some(offer) = offer.take().filter(|_| !superseded()) {
            offer(prefill);
        }
    };
    let mut prefill = PrefillSlot::offering(&mut sink);
    let mut ended = false;
    let _ = decode_waveform_peaks_stream(
        path,
        1024,
        &source,
        &mut prefill,
        |peaks, coverage_seconds, progress| {
            if superseded() {
                return false;
            }
            ended |= progress != OverviewProgress::Partial;
            send(WaveformUpdate::of(
                peaks,
                coverage_seconds,
                progress,
                source.get(),
            ));
            true
        },
        superseded,
    );
    // The decoders end with a last update whenever they decode audio: a
    // decode that ends without one, and was not superseded, decoded none,
    // as of a file they cannot read. Its last update has no peaks, so that
    // the track's overview ends too (#776).
    if !ended && !superseded() {
        send(WaveformUpdate::of(
            Vec::new(),
            0.0,
            OverviewProgress::Truncated,
            source.get(),
        ));
    }
}

/// Saturating conversion from `f64` to `u64`, clamping to `[0, u64::MAX]`.
fn f64_to_u64_saturating(v: f64) -> u64 {
    if v <= 0.0 {
        return 0;
    }
    // u64::MAX is not exactly representable in f64, so any f64 >= 2^63 is
    // close enough to saturate.
    if v >= 9_223_372_036_854_775_808.0 {
        return u64::MAX;
    }
    // Value is non-negative and below the saturation threshold.
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let r = v as u64;
    r
}

/// Lossless `usize`-to-`f32` is impossible on 32/64-bit targets. Precision
/// loss is acceptable here (channel-count reciprocal, typically <=8).
fn usize_to_f32_approx(v: usize) -> f32 {
    #[allow(clippy::cast_precision_loss)]
    let r = v as f32;
    r
}

fn spawn_analysis_worker(
    cmd_rx: Receiver<AnalysisCommand>,
    event_tx: AnalysisOutputs,
    waveform_job_tx: Sender<WaveformDecodeJob>,
    waveform_decode_active_token: Arc<AtomicU64>,
    track_io: TrackIoChannels,
    spectrogram: SpectrogramWorkerHandles,
) -> Option<JoinableThread> {
    crate::worker_thread::spawn_worker("ferrous-analysis", move || {
        let mut state = AnalysisRuntimeState::with_track_io(track_io.requests);
        state.spectrogram_stops = Arc::clone(&spectrogram.stops);
        let mut track_io_replies = track_io.replies;
        let mut session_reports = spectrogram.reports;
        let mut spectrogram_loss_reported = false;
        report_lost_spectrogram_worker(
            &spectrogram.status,
            &mut spectrogram_loss_reported,
            &event_tx,
        );
        loop {
            let ctx = AnalysisContext {
                event_tx: &event_tx,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: waveform_decode_active_token.as_ref(),
                spectrogram_cmd_tx: &spectrogram.cmd_tx,
                spectrogram_decode_generation: spectrogram.decode_generation.as_ref(),
                spectrogram_decode_columns_produced: spectrogram.columns_produced.as_ref(),
                spectrogram_track_length: spectrogram.track_length.as_ref(),
            };
            crossbeam_channel::select! {
                recv(cmd_rx) -> cmd => {
                    let Ok(cmd) = cmd else {
                        return;
                    };
                    event_tx.begin_command(&cmd);
                    let shutdown = matches!(cmd, AnalysisCommand::Shutdown);
                    state.handle_command(cmd, &ctx);
                    if shutdown {
                        // Returning drops the senders the other workers wait
                        // on. The spectrogram worker ends with them, so its
                        // status is not checked again: that is not a failure.
                        return;
                    }
                }
                recv(track_io_replies) -> reply => {
                    if let Ok(reply) = reply {
                        state.handle_track_io_reply(reply, &ctx);
                    } else {
                        track_io_replies = crossbeam_channel::never();
                        state.handle_track_io_lost(&ctx);
                    }
                }
                recv(session_reports) -> report => {
                    if let Ok(report) = report {
                        state.handle_session_report(report, &ctx);
                    } else {
                        // The worker is gone; its status says why.
                        session_reports = crossbeam_channel::never();
                    }
                }
            }
            report_lost_spectrogram_worker(
                &spectrogram.status,
                &mut spectrogram_loss_reported,
                &event_tx,
            );
        }
    })
}

/// Tell the user, once, that the spectrogram decode worker is gone: the
/// commands sent to it fail without a word, so the spectrogram would just
/// stay empty.
fn report_lost_spectrogram_worker(
    status: &SpectrogramWorkerStatus,
    reported: &mut bool,
    event_tx: &dyn AnalysisEventOutput,
) {
    if *reported {
        return;
    }
    let Some(reason) = status.stopped() else {
        return;
    };
    *reported = true;
    let message = format!(
        "The spectrogram is unavailable because {reason}. Restart Ferrous to use it again."
    );
    // Recent Issues logs it; it is logged here only if it cannot get there.
    if event_tx
        .send(AnalysisEvent::WorkerFailed(message.clone()))
        .is_err()
    {
        eprintln!("[ferrous] [analysis] error: {message}");
    }
}

fn small_usize_to_f32(value: usize) -> f32 {
    f32::from(u16::try_from(value).expect("value fits into u16"))
}

fn seconds_from_frames(frames: u64, sample_rate_hz: u64) -> f32 {
    if sample_rate_hz == 0 {
        return 0.0;
    }

    let secs = frames / sample_rate_hz;
    let remainder = frames % sample_rate_hz;
    let nanos = (u128::from(remainder) * 1_000_000_000) / u128::from(sample_rate_hz);
    let nanos = u32::try_from(nanos).unwrap_or(u32::MAX);
    Duration::new(secs, nanos).as_secs_f32()
}

fn emit_snapshot(
    event_tx: &dyn AnalysisEventOutput,
    snapshot: &AnalysisSnapshot,
    pending_channels: &mut Vec<AnalysisSpectrogramChannel>,
    waveform_dirty: &mut bool,
    last_emit: &mut std::time::Instant,
    force: bool,
) {
    if !*waveform_dirty && !force {
        return;
    }
    if !force && last_emit.elapsed() < std::time::Duration::from_millis(16) {
        return;
    }

    pending_channels.clear();
    let out = AnalysisSnapshot {
        waveform_peaks: if *waveform_dirty {
            snapshot.waveform_peaks.clone()
        } else {
            Vec::new()
        },
        waveform_coverage_seconds: snapshot.waveform_coverage_seconds,
        waveform_complete: snapshot.waveform_complete,
        waveform_ends_early: snapshot.waveform_ends_early,
        sample_rate_hz: snapshot.sample_rate_hz,
        track_token: snapshot.track_token,
    };
    let _ = event_tx.send(AnalysisEvent::Snapshot(out));
    *waveform_dirty = false;
    *last_emit = std::time::Instant::now();
}

/// Decode the overview of the file at `path`. `source` tells, for each
/// update, the stamp of the file the decode reads, or `None` if not known.
fn decode_waveform_peaks_stream<F, C>(
    path: &Path,
    max_points: usize,
    source: &Cell<Option<WaveformSourceStamp>>,
    prefill: &mut PrefillSlot<'_>,
    mut on_update: F,
    mut is_cancelled: C,
) -> anyhow::Result<()>
where
    F: FnMut(Vec<f32>, f32, OverviewProgress) -> bool,
    C: FnMut() -> bool,
{
    source.set(None);
    #[cfg(feature = "gst")]
    if is_raw_surround_file(path) {
        return decode_waveform_peaks_stream_gst(
            path,
            max_points,
            source,
            prefill,
            on_update,
            is_cancelled,
        );
    }

    let unreadable = match File::open(path)
        .map_err(anyhow::Error::from)
        .and_then(|file| {
            // The file this handle reads, whichever is at the path later.
            let metadata = file.metadata().ok();
            source.set(metadata.as_ref().and_then(stamp_of));
            prefill.opened(path, metadata);
            decode_waveform_peaks_symphonia(
                Box::new(file),
                max_points,
                prefill,
                &mut on_update,
                &mut is_cancelled,
            )
        }) {
        Ok(true) => return Ok(()),
        Ok(false) => anyhow::anyhow!("no audio could be decoded"),
        Err(error) => error,
    };
    // Symphonia has no demuxer or decoder for the file (Opus, WavPack, and
    // others GStreamer plays), or decoded none of its audio.
    #[cfg(feature = "gst")]
    {
        let _ = unreadable;
        if is_cancelled() {
            return Ok(());
        }
        decode_waveform_peaks_stream_gst(path, max_points, source, prefill, on_update, is_cancelled)
    }
    #[cfg(not(feature = "gst"))]
    Err(unreadable)
}

/// Decode the overview with Symphonia. Returns whether it decoded audio
/// or was cancelled; `false` or an error means it could not read the file.
///
/// The last update is [`OverviewProgress::Complete`] only if the decode
/// reached the end of the file. An error that stops it before, such as a
/// read error, ends it with [`OverviewProgress::Truncated`] and the peaks of
/// the audio before the error. Only a decode that reaches the end builds
/// the summaries `prefill` asks for.
fn decode_waveform_peaks_symphonia<F, C>(
    source: Box<dyn MediaSource>,
    max_points: usize,
    prefill: &mut PrefillSlot<'_>,
    on_update: &mut F,
    is_cancelled: &mut C,
) -> anyhow::Result<bool>
where
    F: FnMut(Vec<f32>, f32, OverviewProgress) -> bool,
    C: FnMut() -> bool,
{
    if is_cancelled() {
        return Ok(true);
    }
    let mut format = probe_audio(source)?;

    let track = format
        .default_track()
        .ok_or_else(|| anyhow::anyhow!("no default track"))?;
    let track_id = track.id;

    let mut audio_decoder =
        symphonia::default::get_codecs().make(&track.codec_params, &DecoderOptions::default())?;
    let (sample_rate_hz, track_channels) = symphonia_track_shape(&track.codec_params);
    let codec = track.codec_params.codec;
    let expected_frames = track.codec_params.n_frames;
    let estimated_frames = track.codec_params.n_frames.unwrap_or(sample_rate_hz * 240);
    // The detail service reads the file with the same reader and decoder.
    let mut builder = prefill
        .builder(sample_rate_hz, track_channels, false)
        .map(|builder| builder.expecting(track.codec_params.n_frames));

    let mut sample_buf: Option<SampleBuffer<f32>> = None;
    let mut waveform = WaveformAccumulator::new(max_points, estimated_frames, sample_rate_hz);

    let mut decoded_any = false;
    // Where the decoded timeline ends: the frame after the last packet that
    // decoded. A damaged packet inside the file leaves a gap, not an end.
    let mut timeline_end = 0_u64;
    let reached_end = loop {
        if is_cancelled() {
            return Ok(true);
        }
        let packet = match format.next_packet() {
            Ok(packet) => packet,
            Err(SymphoniaError::IoError(err)) if err.kind() == ErrorKind::UnexpectedEof => {
                break true;
            }
            // Any other error stops the decode short of the end. That
            // includes a reset at the next link of a chained Ogg file:
            // Symphonia 0.5 would go on with the last link, not the next.
            Err(_) => break false,
        };

        if packet.track_id() != track_id {
            continue;
        }

        let decoded_audio = match audio_decoder.decode(&packet) {
            Ok(decoded_audio) => decoded_audio,
            // A damaged packet; the next one may decode.
            Err(SymphoniaError::DecodeError(_)) => continue,
            Err(SymphoniaError::IoError(err)) if err.kind() == ErrorKind::UnexpectedEof => {
                // The detail service stops at this error.
                if let Some(builder) = builder.as_mut() {
                    builder.fail();
                }
                continue;
            }
            Err(_) => break false,
        };

        let spec = *decoded_audio.spec();
        let channels = spec.channels.count().max(1);
        let decoded_capacity = decoded_audio.capacity();
        let buf = ensure_sample_buffer(&mut sample_buf, decoded_capacity, spec);
        buf.copy_interleaved_ref(decoded_audio);

        let samples = buf.samples();
        decoded_any |= !samples.is_empty();
        let first_frame = packet_first_frame(format.as_ref(), track_id, packet.ts(), spec.rate);
        timeline_end = timeline_end.max(first_frame + usize_to_u64(samples.len() / channels));
        if let Some(builder) = builder.as_mut() {
            builder.push(first_frame, samples, channels);
        }
        if !waveform.push_frames(samples, channels, on_update, is_cancelled) {
            return Ok(true);
        }
    };

    if !decoded_any {
        return Ok(false);
    }
    if reached_end {
        prefill.finished(builder);
    }
    if !is_cancelled() {
        let progress = if !reached_end {
            OverviewProgress::Truncated
        } else if let Some(frames) = cut_off_frames(codec, expected_frames, sample_rate_hz) {
            if timeline_end < frames {
                OverviewProgress::EndsEarly(CutOff {
                    frames: frame_name(codec),
                    end_frame: timeline_end,
                    sample_rate_hz,
                })
            } else {
                OverviewProgress::Complete
            }
        } else {
            OverviewProgress::Complete
        };
        let coverage_seconds = waveform.coverage_seconds();
        let _ = on_update(waveform.finish(), coverage_seconds, progress);
    }
    Ok(true)
}

/// What the user is told of a file cut off at `seconds`, whose frames are
/// called `frames` (`None` for PCM). The pane says "The file ends at" the
/// same time.
pub(crate) fn ends_early_message(path: &Path, frames: Option<&str>, seconds: f32) -> String {
    let name = path
        .file_name()
        .map_or_else(|| path.to_string_lossy(), |name| name.to_string_lossy());
    let at = format_track_time(seconds);
    match frames {
        Some(frames) => format!(
            "{name} ends early. The last {frames} frame is cut off, so playback stops at {at}."
        ),
        None => format!("{name} ends early. Its audio is cut off, so playback stops at {at}."),
    }
}

/// `seconds` as the UI shows a time in a track: `4:02`, or `1:02:03`.
fn format_track_time(seconds: f32) -> String {
    let whole = f64_to_u64_saturating(f64::from(seconds).floor());
    let (hours, minutes, secs) = (whole / 3600, whole / 60 % 60, whole % 60);
    if hours > 0 {
        format!("{hours}:{minutes:02}:{secs:02}")
    } else {
        format!("{minutes}:{secs:02}")
    }
}

/// Whether `codec` is one whose header gives the exact length of the file
/// in frames: lossless codecs and PCM.
fn exact_length_codec(codec: CodecType) -> bool {
    use symphonia::core::codecs as c;
    [
        c::CODEC_TYPE_FLAC,
        c::CODEC_TYPE_ALAC,
        c::CODEC_TYPE_WAVPACK,
        c::CODEC_TYPE_PCM_U8,
        c::CODEC_TYPE_PCM_S8,
        c::CODEC_TYPE_PCM_S16LE,
        c::CODEC_TYPE_PCM_S16BE,
        c::CODEC_TYPE_PCM_S24LE,
        c::CODEC_TYPE_PCM_S24BE,
        c::CODEC_TYPE_PCM_S32LE,
        c::CODEC_TYPE_PCM_S32BE,
        c::CODEC_TYPE_PCM_F32LE,
        c::CODEC_TYPE_PCM_F32BE,
        c::CODEC_TYPE_PCM_F64LE,
        c::CODEC_TYPE_PCM_F64BE,
        c::CODEC_TYPE_PCM_ALAW,
        c::CODEC_TYPE_PCM_MULAW,
    ]
    .contains(&codec)
}

/// The fewest frames a decode of a file whose header gives `expected` frames
/// reaches unless the file was cut off, or `None` if its header does not
/// say exactly: a lossy codec's length is an estimate. It allows 50 ms,
/// less than the shortest FLAC frame of 4,096 samples at 48 kHz.
fn cut_off_frames(codec: CodecType, expected: Option<u64>, sample_rate_hz: u64) -> Option<u64> {
    let expected = expected.filter(|_| exact_length_codec(codec))?;
    Some(expected.saturating_sub((sample_rate_hz / 20).max(1)))
}

/// What the frames of `codec` are called, for the user; `None` for PCM.
fn frame_name(codec: CodecType) -> Option<&'static str> {
    use symphonia::core::codecs::{CODEC_TYPE_ALAC, CODEC_TYPE_FLAC, CODEC_TYPE_WAVPACK};
    if codec == CODEC_TYPE_FLAC {
        Some("FLAC")
    } else if codec == CODEC_TYPE_ALAC {
        Some("ALAC")
    } else if codec == CODEC_TYPE_WAVPACK {
        Some("WavPack")
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crossbeam_channel::unbounded;
    use std::io::Write as IoWrite;
    use std::time::Duration;

    #[test]
    fn overview_preserves_transients_at_every_sample_offset() {
        use std::io::{Seek, SeekFrom};
        for rate in [48_000, 192_000] {
            let path = write_engine_test_wave(1, rate);
            let mut file = std::fs::OpenOptions::new()
                .write(true)
                .open(&path)
                .expect("fixture");
            file.seek(SeekFrom::Start(44)).expect("PCM start");
            file.write_all(&vec![0_u8; rate as usize * 2])
                .expect("silence");
            for frame in 0..16 {
                file.seek(SeekFrom::Start(44 + frame * 2))
                    .expect("transient position");
                file.write_all(&30_000_i16.to_le_bytes())
                    .expect("transient");
                let mut maximum = 0.0_f32;
                decode_waveform_peaks_stream(
                    &path,
                    1024,
                    &Cell::new(None),
                    &mut PrefillSlot::default(),
                    |peaks, _, progress| {
                        if progress == OverviewProgress::Complete {
                            maximum = peaks.iter().copied().fold(0.0_f32, f32::max);
                        }
                        true
                    },
                    || false,
                )
                .expect("overview decode");
                assert!(maximum > 0.91, "missing frame {frame} at {rate} Hz");
                file.seek(SeekFrom::Start(44 + frame * 2))
                    .expect("clear position");
                file.write_all(&0_i16.to_le_bytes())
                    .expect("clear transient");
            }
            drop(file);
            std::fs::remove_file(path).expect("remove fixture");
        }
    }

    /// A temporary copy of `bytes` named `name`.
    fn write_fixture(name: &str, bytes: &[u8]) -> PathBuf {
        static NEXT_FIXTURE: AtomicU64 = AtomicU64::new(0);
        let path = std::env::temp_dir().join(format!(
            "ferrous-analysis-{}-{}-{name}",
            std::process::id(),
            NEXT_FIXTURE.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::write(&path, bytes).expect("write fixture");
        path
    }

    /// A 0.1 s mono 440 Hz tone at 8 kHz as 16-bit AIFF.
    fn aiff_tone() -> Vec<u8> {
        let rate: u32 = 8_000;
        let frames = rate / 10;
        let mut samples = Vec::new();
        for frame in 0..frames {
            let t = f64::from(frame) / f64::from(rate);
            let value = ((t * 440.0 * std::f64::consts::TAU).sin() * 16_000.0) as i16;
            samples.extend_from_slice(&value.to_be_bytes());
        }
        // The rate as an 80-bit extended float: 8000 = 1.953125 × 2^12.
        let mut rate_bytes = (16_383_u16 + 12).to_be_bytes().to_vec();
        rate_bytes.extend_from_slice(&(u64::from(rate) << (63 - 12)).to_be_bytes());
        let mut comm = Vec::new();
        comm.extend_from_slice(&1_u16.to_be_bytes());
        comm.extend_from_slice(&frames.to_be_bytes());
        comm.extend_from_slice(&16_u16.to_be_bytes());
        comm.extend_from_slice(&rate_bytes);
        let ssnd_size = u32::try_from(8 + samples.len()).unwrap();
        let mut body = b"AIFFCOMM".to_vec();
        body.extend_from_slice(&u32::try_from(comm.len()).unwrap().to_be_bytes());
        body.extend_from_slice(&comm);
        body.extend_from_slice(b"SSND");
        body.extend_from_slice(&ssnd_size.to_be_bytes());
        body.extend_from_slice(&[0; 8]);
        body.extend_from_slice(&samples);
        let mut bytes = b"FORM".to_vec();
        bytes.extend_from_slice(&u32::try_from(body.len()).unwrap().to_be_bytes());
        bytes.extend_from_slice(&body);
        bytes
    }

    /// The overview the waveform worker publishes for `path`, if any.
    fn overview(path: &Path) -> Option<Vec<f32>> {
        let mut overview = None;
        let _ = decode_waveform_peaks_stream(
            path,
            1024,
            &Cell::new(None),
            &mut PrefillSlot::default(),
            |peaks, _, progress| {
                if progress == OverviewProgress::Complete {
                    overview = Some(peaks);
                }
                true
            },
            || false,
        );
        overview
    }

    #[test]
    fn overviews_cover_alac_and_aiff() {
        for (name, bytes) in [
            ("tone.m4a", include_bytes!("fixtures/tag-tone.m4a").to_vec()),
            ("tone.aiff", aiff_tone()),
        ] {
            let path = write_fixture(name, &bytes);
            let peaks = overview(&path).unwrap_or_else(|| panic!("no overview of {name}"));
            let loudest = peaks.iter().copied().fold(0.0_f32, f32::max);
            assert!(loudest > 0.05, "{name}: {loudest}");
            std::fs::remove_file(path).expect("remove fixture");
        }
    }

    /// Symphonia has no Opus or WavPack decoder, and reads nothing from a
    /// WAV whose data chunk claims no data, which GStreamer reads to the end.
    #[cfg(feature = "gst")]
    #[test]
    fn overviews_fall_back_to_gstreamer_for_files_symphonia_cannot_decode() {
        let wave = write_engine_test_wave(1, 8_000);
        let mut unsized_wave = std::fs::read(&wave).expect("read fixture");
        unsized_wave[40..44].copy_from_slice(&0_u32.to_le_bytes());
        std::fs::remove_file(wave).expect("remove fixture");
        for (name, bytes) in [
            (
                "tone.opus",
                include_bytes!("fixtures/tag-tone.opus").to_vec(),
            ),
            ("tone.wv", include_bytes!("fixtures/tag-tone.wv").to_vec()),
            ("unsized.wav", unsized_wave),
        ] {
            let path = write_fixture(name, &bytes);
            let peaks = overview(&path).unwrap_or_else(|| panic!("no overview of {name}"));
            let loudest = peaks.iter().copied().fold(0.0_f32, f32::max);
            assert!(loudest > 0.05, "{name}: {loudest}");

            // The detail view and level meter decode it as well.
            let window = decode_waveform_window_cancellable(&path, 0.0, 0.1, 64, &|| false)
                .unwrap_or_else(|error| panic!("{name}: {error}"));
            assert!(
                window.extrema.iter().any(|&value| value > 0.05),
                "{name}: {:?}",
                window.extrema
            );
            std::fs::remove_file(path).expect("remove fixture");
        }
    }

    /// Write a mono 16-bit PCM WAV and return its path.  Used by the
    /// end-to-end engine tests below to drive the real decode worker.
    fn write_engine_test_wave(seconds: u32, sample_rate: u32) -> std::path::PathBuf {
        write_engine_test_wave_frames(seconds * sample_rate, sample_rate)
    }

    /// [`write_engine_test_wave`] `frames` long.
    fn write_engine_test_wave_frames(frames: u32, sample_rate: u32) -> std::path::PathBuf {
        let samples_len = usize::try_from(frames).unwrap_or(0);
        static NEXT_FIXTURE: AtomicU64 = AtomicU64::new(0);
        let mut path = std::env::temp_dir();
        path.push(format!(
            "ferrous-analysis-engine-{}-{}.wav",
            std::process::id(),
            NEXT_FIXTURE.fetch_add(1, Ordering::Relaxed)
        ));
        let data_bytes = u32::try_from(samples_len.saturating_mul(2)).unwrap();
        let mut file = std::fs::File::create(&path).unwrap();
        file.write_all(b"RIFF").unwrap();
        file.write_all(&(36 + data_bytes).to_le_bytes()).unwrap();
        file.write_all(b"WAVEfmt ").unwrap();
        file.write_all(&16_u32.to_le_bytes()).unwrap();
        file.write_all(&1_u16.to_le_bytes()).unwrap();
        file.write_all(&1_u16.to_le_bytes()).unwrap();
        file.write_all(&sample_rate.to_le_bytes()).unwrap();
        file.write_all(&(sample_rate * 2).to_le_bytes()).unwrap();
        file.write_all(&2_u16.to_le_bytes()).unwrap();
        file.write_all(&16_u16.to_le_bytes()).unwrap();
        file.write_all(b"data").unwrap();
        file.write_all(&data_bytes.to_le_bytes()).unwrap();
        for i in 0..samples_len {
            let t = i as f32 / sample_rate as f32;
            let sample = (t * 440.0).sin() * 0.5;
            let value = (sample * 32_767.0) as i16;
            file.write_all(&value.to_le_bytes()).unwrap();
        }
        path
    }

    fn drain_events(rx: &Receiver<AnalysisEvent>, dur: Duration) -> Vec<AnalysisEvent> {
        let mut out = Vec::new();
        let deadline = std::time::Instant::now() + dur;
        loop {
            let now = std::time::Instant::now();
            if now >= deadline {
                break;
            }
            match rx.recv_timeout(deadline - now) {
                Ok(event) => out.push(event),
                Err(_) => break,
            }
        }
        out
    }

    fn summarize(events: &[AnalysisEvent]) -> String {
        events
            .iter()
            .map(|e| match e {
                AnalysisEvent::PrecomputedSpectrogramChunk(c) => format!(
                    "chunk(cols={}, start={}, est={}, hop={}, reset={}, clear={}, complete={})",
                    c.column_count,
                    c.start_column_index,
                    c.total_columns_estimate,
                    c.hop_size,
                    c.buffer_reset,
                    c.clear_history,
                    c.complete,
                ),
                AnalysisEvent::Snapshot(_) => "snapshot".to_string(),
                AnalysisEvent::WorkerFailed(message) => format!("failed({message})"),
                AnalysisEvent::FileEndsEarly { message, .. } => format!("ends-early({message})"),
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    /// Every event left in `rx`. Fails if a sender remains, which means a
    /// thread holding one is still running.
    fn events_after_threads_ended<T>(rx: &Receiver<T>) -> Vec<T> {
        let events: Vec<_> = rx.try_iter().collect();
        assert_eq!(
            rx.try_recv().err(),
            Some(crossbeam_channel::TryRecvError::Disconnected),
            "a thread still holds the channel"
        );
        events
    }

    fn assert_no_worker_failure(events: &[AnalysisEvent]) {
        assert!(
            !events
                .iter()
                .any(|event| matches!(event, AnalysisEvent::WorkerFailed(_))),
            "shutdown reported a failure:\n{}",
            summarize(events)
        );
    }

    #[test]
    fn dropping_the_engine_stops_its_threads_while_others_hold_its_sender() {
        let (mut engine, event_rx) = AnalysisEngine::new();
        // The playback engine holds one of these for as long as it runs.
        let playback_sender = engine.sender();
        assert_eq!(engine.running_threads(), 4);

        assert_eq!(engine.stop_threads(), 0);
        drop(engine);

        assert_no_worker_failure(&events_after_threads_ended(&event_rx));
        assert!(
            playback_sender
                .send(AnalysisCommand::PositionUpdate(1.0))
                .is_err(),
            "the analysis thread still takes commands"
        );
    }

    #[test]
    fn dropping_a_busy_engine_stops_its_decodes_and_blocked_sends() {
        let path = write_engine_test_wave(10, 16_000);
        // Nothing drains this, so the spectrogram worker blocks on its
        // output, as when the UI stops reading during shutdown.
        let (spectral_tx, spectral_rx) = crossbeam_channel::bounded(1);
        let (engine, event_rx) =
            AnalysisEngine::new_with_spectrogram_output(Some(SpectrogramOutputRoute {
                sender: spectral_tx,
                generation: Arc::new(AtomicU64::new(0)),
                stops: Arc::default(),
            }));
        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        let deadline = std::time::Instant::now() + Duration::from_secs(10);
        while !spectral_rx.is_full() {
            assert!(
                std::time::Instant::now() < deadline,
                "the spectrogram produced no output"
            );
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(engine.running_threads(), 4);
        let finished: Vec<_> = engine
            .threads
            .iter()
            .map(JoinableThread::finished)
            .collect();
        drop(engine);

        // Wait for the threads themselves, not the shutdown bound, which a
        // loaded machine can outlast.
        for thread in finished {
            assert_eq!(
                thread.recv_timeout(Duration::from_secs(20)),
                Err(crossbeam_channel::RecvTimeoutError::Disconnected),
                "a thread did not stop"
            );
        }
        events_after_threads_ended(&spectral_rx);
        assert_no_worker_failure(&events_after_threads_ended(&event_rx));
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn a_spectrogram_worker_that_cannot_start_is_reported() {
        session::spawn_test_hooks::fail_next_spawn();
        let (engine, event_rx) = AnalysisEngine::new();

        // Nothing has to be sent to the missing worker for the user to hear.
        let message = loop {
            match event_rx.recv_timeout(Duration::from_secs(5)) {
                Ok(AnalysisEvent::WorkerFailed(message)) => break message,
                Ok(_) => {}
                Err(error) => panic!("the failed start is not reported: {error}"),
            }
        };
        assert_eq!(
            message,
            "The spectrogram is unavailable because its thread could not start \
             (injected spawn failure). Restart Ferrous to use it again."
        );
        drop(engine);
    }

    #[test]
    fn a_lost_spectrogram_worker_is_reported_once() {
        let status = SpectrogramWorkerStatus::default();
        let (event_tx, event_rx) = unbounded::<AnalysisEvent>();
        let mut reported = false;

        report_lost_spectrogram_worker(&status, &mut reported, &event_tx);
        assert!(
            event_rx.try_recv().is_err(),
            "a running worker is not reported"
        );

        session::stop_spectrogram_worker_for_test(&status);
        report_lost_spectrogram_worker(&status, &mut reported, &event_tx);
        report_lost_spectrogram_worker(&status, &mut reported, &event_tx);
        let reports: Vec<_> = event_rx.try_iter().collect();
        assert!(
            matches!(
                reports.as_slice(),
                [AnalysisEvent::WorkerFailed(message)]
                    if message.contains("because it stopped unexpectedly")
            ),
            "{reports:?}"
        );
    }

    // End-to-end: while stopped, the middle-click zoom reset must still
    // produce spectrogram data chunks for the new zoom level (the worker
    // decodes from the track start and parks after its lookahead), so the
    // UI can refill instead of staying black.
    #[test]
    fn stopped_zoom_reset_pipeline_covers_stopped_viewport() {
        // Long enough that the default-zoom viewport does not cover the
        // whole track.  If the stop's seek to 0 leaves the old 315 s
        // position cached, the following zoom restart begins around 80 s
        // and still emits plenty of data -- just none for viewport column 0.
        let path = write_engine_test_wave(320, 8_000);
        let (engine, event_rx) = AnalysisEngine::new();

        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(
            SpectrogramDisplayMode::Centered,
        ));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(1_165));
        engine.command(AnalysisCommand::SetSpectrogramZoomLevel(0.1));
        engine.command(AnalysisCommand::PositionUpdate(315.0));
        let _ = drain_events(&event_rx, Duration::from_millis(600));

        // What the bridge sends when a centered view stops.
        eprintln!("=== STOP (SeekPosition 0) ===");
        engine.command(AnalysisCommand::SeekPosition(0.0));
        let stop_events = drain_events(&event_rx, Duration::from_millis(600));
        eprintln!("after stop:\n{}", summarize(&stop_events));

        eprintln!("=== MIDDLE-CLICK ZOOM RESET (1.0) ===");
        engine.command(AnalysisCommand::SetSpectrogramZoomLevel(1.0));
        let reset_events = drain_events(&event_rx, Duration::from_millis(1_500));
        eprintln!("after zoom reset:\n{}", summarize(&reset_events));

        let default_zoom_chunks = reset_events
            .iter()
            .filter(|e| {
                matches!(
                    e,
                    AnalysisEvent::PrecomputedSpectrogramChunk(c)
                        if c.column_count > 0
                            && usize::try_from(c.hop_size).ok() == Some(column_hop::reference_hop(8_000))
                )
            })
            .collect::<Vec<_>>();
        let covers_stopped_viewport = default_zoom_chunks.iter().any(|event| {
            matches!(
                event,
                AnalysisEvent::PrecomputedSpectrogramChunk(c)
                    if c.start_column_index == 0
            )
        });
        let _ = std::fs::remove_file(path);
        assert!(
            covers_stopped_viewport,
            "zoom reset while stopped must decode column 0, got:\n{}",
            summarize(&reset_events),
        );
    }

    /// The zoom of the stop tests: a sixth, at which the columns of a WAV
    /// at 8 kHz are 1024 frames apart, which keeps them few.
    const STOP_ZOOM: f32 = 171.0 / 1024.0;
    /// Columns a second of a WAV at 8 kHz, at [`STOP_ZOOM`].
    const STOP_COLUMNS_PER_SECOND: f64 = 8_000.0 / 1_024.0;
    /// The seconds a 1,165-pixel view shows of it at [`STOP_ZOOM`].
    const STOP_WINDOW_SECONDS: f64 = 1_165.0 / STOP_COLUMNS_PER_SECOND;

    #[test]
    fn the_stop_tests_have_long_columns() {
        assert_eq!(column_hop::column_hop(8_000, STOP_ZOOM), 1024);
        let window = centered_view::window_seconds(1_165, STOP_ZOOM, 8_000);
        assert!((window - STOP_WINDOW_SECONDS).abs() < 0.05, "{window}");
    }

    fn stop_column(seconds: f64) -> u64 {
        f64_to_u64_saturating(seconds * STOP_COLUMNS_PER_SECOND)
    }

    /// 8 kHz zoomed in 16 times is 16 samples a column, at the floor,
    /// which Qt draws a pixel each: a 3440 pixel view shows 3440 columns,
    /// 6.88 s. Once the session has decoded the end of the file, a seek near
    /// it judges the view that ends there, as Qt shows it, and decodes every
    /// column of it; they fit the ring the pane sizes for the session. At
    /// 16x of the 171-sample reference hop the view would be 4.6 s, which
    /// the columns decoded for the first seek cover, and its left 1.3 s
    /// would stay black.
    #[test]
    fn a_centered_seek_near_the_end_at_a_floored_hop_decodes_the_whole_view() {
        const WIDTH: u32 = 3_440;
        let path = write_engine_test_wave(120, 8_000);
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        engine.command(AnalysisCommand::SetFftSize(512));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(
            SpectrogramDisplayMode::Centered,
        ));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(WIDTH));
        engine.command(AnalysisCommand::SetSpectrogramZoomLevel(16.0));
        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::PositionUpdate(0.0));
        let mut ring = ModelRing::default();
        fill_ring_until(&events, &mut ring, "the track did not start", |ring| {
            ring.first().is_some()
        });
        let generation = ring.generation;
        engine.command(AnalysisCommand::SeekPosition(119.0));
        engine.command(AnalysisCommand::PositionUpdate(119.0));
        fill_ring_until(&events, &mut ring, "the end was not decoded", |ring| {
            ring.generation > generation && ring.complete
        });
        let end = ring.columns.last().unwrap().1;
        // The end of the audio, 60,000 columns in.
        assert!(end.abs_diff(120 * 8_000 / 16) <= 32, "{:?}", ring.columns);
        // Qt's view of the end: a column a pixel, its last column the last.
        let view_left = end - u64::from(WIDTH);

        engine.command(AnalysisCommand::SeekPosition(119.0));
        engine.command(AnalysisCommand::PositionUpdate(119.0));
        fill_ring_until(
            &events,
            &mut ring,
            "the view of the end was not decoded",
            |ring| ring.complete && ring.covers(view_left, end - 1),
        );
        drop(engine);
        std::fs::remove_file(path).expect("remove fixture");

        let hop = column_hop::column_hop(8_000, 16.0);
        assert_eq!(hop, column_hop::MIN_COLUMN_HOP);
        let first = ring.first().unwrap();
        let capacity = retention::SpectrogramBufferConfig {
            width: WIDTH,
            sample_rate: 8_000,
            hop: u32::try_from(hop).unwrap(),
            bins: 257,
            channels: 1,
            zoom: 16.0,
            centered: true,
        }
        .limits(retention::lookahead_seconds())
        .capacity;
        assert!(capacity >= end - first, "{capacity} for {first}..{end}");
    }

    /// An engine showing a `seconds` long track centered in a 1,165-pixel
    /// view at [`STOP_ZOOM`], with the ring its output fills.
    fn centered_engine_on_wave(seconds: u32) -> (AnalysisEngine, Receiver<AnalysisEvent>, PathBuf) {
        let path = write_engine_test_wave(seconds, 8_000);
        let (engine, events) = centered_engine_on(&path);
        (engine, events, path)
    }

    /// An engine showing `path` centered in a 1,165-pixel view at
    /// [`STOP_ZOOM`].
    fn centered_engine_on(path: &Path) -> (AnalysisEngine, Receiver<AnalysisEvent>) {
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        engine.command(AnalysisCommand::SetSpectrogramZoomLevel(STOP_ZOOM));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(
            SpectrogramDisplayMode::Centered,
        ));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(1_165));
        engine.command(AnalysisCommand::SetTrack {
            path: path.to_path_buf(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::PositionUpdate(0.0));
        (engine, events)
    }

    /// Take what the engine sends over `duration` into `ring`.
    fn take_for(events: &Receiver<AnalysisEvent>, ring: &mut ModelRing, duration: Duration) {
        for event in drain_events(events, duration) {
            match event {
                AnalysisEvent::PrecomputedSpectrogramChunk(chunk) => ring.take(&chunk),
                AnalysisEvent::WorkerFailed(error) => panic!("{error}"),
                AnalysisEvent::Snapshot(_) | AnalysisEvent::FileEndsEarly { .. } => {}
            }
        }
    }

    /// A centered stop is a seek to the start. When the ring still holds
    /// the view there, as it holds the whole track when the view shows all
    /// of it, or the start of a longer one that played for a while, the
    /// session keeps its columns: nothing restarts, resets or is decoded
    /// again, and playing the track again keeps them as well.
    #[test]
    fn a_centered_stop_keeps_the_columns_that_cover_the_view_of_the_start() {
        // The whole track in view; a longer track whose start the ring
        // still holds, after a minute of playback.
        for (seconds, played) in [(30, 20.0), (320, 60.0)] {
            let (engine, events, path) = centered_engine_on_wave(seconds);
            engine.command(AnalysisCommand::PositionUpdate(played));
            let mut ring = ModelRing::default();
            fill_ring_until(&events, &mut ring, "the track was not decoded", |ring| {
                ring.complete && ring.columns.len() == 1 && ring.first() == Some(0)
            });
            // The last column, a little before the end of the audio.
            let end = ring.columns[0].1 - 1;
            assert!(
                end + 8 > stop_column(f64::from(seconds)),
                "{:?}",
                ring.columns
            );
            let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
            let (resets, columns) = (ring.resets, ring.columns_taken);

            // Stop, then play again from the start, as the bridge sends.
            engine.command(AnalysisCommand::SeekPosition(0.0));
            take_for(&events, &mut ring, Duration::from_millis(400));
            engine.command(AnalysisCommand::SeekPosition(0.04));
            engine.command(AnalysisCommand::PositionUpdate(0.08));
            take_for(&events, &mut ring, Duration::from_millis(400));

            let case = format!("{seconds} s played to {played} s");
            assert_eq!(
                engine.spectrogram_decode_generation.load(Ordering::Relaxed),
                generation,
                "{case}: no session restarted"
            );
            assert_eq!(ring.resets, resets, "{case}: nothing reset the ring");
            assert_eq!(ring.columns_taken, columns, "{case}: nothing decoded again");
            assert!(ring.covers(0, end), "{case}: {:?}", ring.columns);
            drop(engine);
            std::fs::remove_file(path).expect("remove fixture");
        }
    }

    /// A centered stop whose view at the start the ring no longer holds,
    /// after a seek near the end or while a far region still decodes,
    /// refills it from the start with a clearing reset, and a stale
    /// session's columns do not land in it. Playing again then keeps the
    /// refilled columns.
    #[test]
    fn a_centered_stop_refills_the_view_of_the_start_the_ring_no_longer_holds() {
        for wait_for_the_far_region in [true, false] {
            let (engine, events, path) = centered_engine_on_wave(400);
            let mut ring = ModelRing::default();
            fill_ring_until(&events, &mut ring, "the track did not start", |ring| {
                ring.first().is_some()
            });
            // Far outside what the first session decodes: a new session
            // decodes the view there.
            let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
            engine.command(AnalysisCommand::SeekPosition(380.0));
            engine.command(AnalysisCommand::PositionUpdate(380.0));
            if wait_for_the_far_region {
                // The session decodes to the end of the file and parks.
                fill_ring_until(&events, &mut ring, "the end was not decoded", |ring| {
                    ring.generation > generation
                        && ring.complete
                        && ring.first().is_some_and(|first| first > stop_column(200.0))
                });
            }
            let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
            let resets = ring.resets;

            engine.command(AnalysisCommand::SeekPosition(0.0));
            let case = format!("waited for the far region: {wait_for_the_far_region}");
            let what = format!("{case}: the view of the start was not refilled");
            let view_end = stop_column(STOP_WINDOW_SECONDS);
            fill_ring_until(&events, &mut ring, &what, |ring| {
                ring.generation > generation && ring.covers(0, view_end)
            });
            assert!(ring.resets > resets, "{case}: the refill reset the ring");
            // No column of the far session lands after the refill's reset.
            assert_eq!(ring.first(), Some(0), "{case}: {:?}", ring.columns);
            assert_eq!(ring.columns.len(), 1, "{case}: {:?}", ring.columns);

            // The refilled columns cover the view when playback resumes.
            fill_ring_until(&events, &mut ring, "the refill did not park", |ring| {
                ring.covers(0, stop_column(STOP_WINDOW_SECONDS + 10.0))
            });
            let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
            let resets = ring.resets;
            engine.command(AnalysisCommand::SeekPosition(0.04));
            engine.command(AnalysisCommand::PositionUpdate(0.08));
            take_for(&events, &mut ring, Duration::from_millis(400));
            assert_eq!(
                engine.spectrogram_decode_generation.load(Ordering::Relaxed),
                generation,
                "{case}"
            );
            assert_eq!(ring.resets, resets, "{case}");
            assert_eq!(ring.first(), Some(0), "{case}: {:?}", ring.columns);
            drop(engine);
            std::fs::remove_file(path).expect("remove fixture");
        }
    }

    /// A session that fails while it decodes ahead clears the view and
    /// ends. A centered stop then starts a fresh session, which fills the
    /// view, and a replay keeps it.
    #[test]
    fn a_centered_stop_after_a_failed_session_starts_a_fresh_one() {
        let path = write_engine_test_wave(30, 8_000);
        session::decode_test_hooks::fail_reads_of(&path, 20);
        let (engine, events) = centered_engine_on(&path);
        let mut ring = ModelRing::default();
        let deadline = std::time::Instant::now() + Duration::from_secs(30);
        loop {
            let left = deadline.saturating_duration_since(std::time::Instant::now());
            match events.recv_timeout(left) {
                Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => ring.take(&chunk),
                Ok(AnalysisEvent::WorkerFailed(message)) => {
                    assert!(message.contains("decoding failed (injected)"), "{message}");
                    break;
                }
                Ok(AnalysisEvent::Snapshot(_) | AnalysisEvent::FileEndsEarly { .. }) => {}
                Err(error) => panic!("the session did not fail: {error}"),
            }
        }
        assert!(!ring.complete);
        let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);

        engine.command(AnalysisCommand::SeekPosition(0.0));
        fill_ring_until(
            &events,
            &mut ring,
            "no fresh session after the stop",
            |ring| {
                ring.generation > generation
                    && ring.complete
                    && ring.columns.len() == 1
                    && ring.first() == Some(0)
            },
        );
        let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
        let resets = ring.resets;

        // The replay finds the columns of its view decoded.
        engine.command(AnalysisCommand::SeekPosition(0.04));
        engine.command(AnalysisCommand::PositionUpdate(0.08));
        take_for(&events, &mut ring, Duration::from_millis(400));
        assert_eq!(
            engine.spectrogram_decode_generation.load(Ordering::Relaxed),
            generation
        );
        assert_eq!(ring.resets, resets);
        drop(engine);
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// An engine showing `path` centered in a 1,165-pixel view at zoom 1,
    /// with its playhead at the start: of 8 kHz audio, 46.78 columns a
    /// second, so the view shows 24.9 s.
    fn moved_view_engine_on(path: &Path) -> (AnalysisEngine, Receiver<AnalysisEvent>) {
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(
            SpectrogramDisplayMode::Centered,
        ));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(1_165));
        engine.command(AnalysisCommand::SetTrack {
            path: path.to_path_buf(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::PositionUpdate(0.0));
        (engine, events)
    }

    /// The column of 8 kHz audio at zoom 1, 171 samples each, at `seconds`.
    fn moved_view_column(seconds: f64) -> u64 {
        f64_to_u64_saturating(seconds * 8_000.0 / 171.0)
    }

    /// A view the user moves is decoded where it is, wherever the playhead
    /// is: a drag that sends the view's anchor many times restarts the
    /// session once, which seeks only on along the drag, and following the
    /// playhead again decodes its view, with no column of the moved view's
    /// session landing after it.
    #[test]
    fn a_moved_view_is_decoded_where_it_is_and_a_drag_restarts_once() {
        let path = write_engine_test_wave(400, 8_000);
        let (engine, events) = moved_view_engine_on(&path);
        let mut ring = ModelRing::default();
        fill_ring_until(
            &events,
            &mut ring,
            "the playhead's view was not decoded",
            |ring| ring.covers(0, moved_view_column(24.0)),
        );
        let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
        let resets = ring.resets;
        let session_resets = ring.session_resets.len();

        // Dragged to 300 s and on to 310 s, far past what the session
        // decodes for the playhead.
        for step in 0..=20_i32 {
            engine.command(AnalysisCommand::SetSpectrogramViewAnchor {
                track_token: 1,
                center_seconds: Some(300.0 + f64::from(step) * 0.5),
            });
        }
        fill_ring_until(
            &events,
            &mut ring,
            "the moved view was not decoded",
            |ring| {
                ring.generation > generation
                    && ring.covers(moved_view_column(297.6), moved_view_column(322.4))
            },
        );
        assert_eq!(
            engine.spectrogram_decode_generation.load(Ordering::Relaxed),
            generation + 1,
            "one session for the whole drag"
        );
        // The refill's clear, and the resets of its session: its first and
        // those of its seeks. The session takes the anchors queued for it
        // at once and acts on the last (see the session's tests), but the
        // drag can reach it in more than one batch, as a user's drag does:
        // then it seeks for each batch whose view it would not decode soon
        // enough, each time on along the drag, up to where it ended.
        let drag_resets = &ring.session_resets[session_resets..];
        assert_eq!(
            ring.resets - resets - drag_resets.len(),
            1,
            "one clear: {drag_resets:?}"
        );
        assert!(
            !drag_resets.is_empty()
                && drag_resets
                    .iter()
                    .all(|&(reset_generation, _)| reset_generation == generation + 1),
            "{drag_resets:?}"
        );
        assert!(
            drag_resets.windows(2).all(|pair| pair[0].1 < pair[1].1)
                && drag_resets.iter().all(|&(_, start)| {
                    (moved_view_column(270.0)..=moved_view_column(297.6)).contains(&start)
                }),
            "{drag_resets:?}"
        );
        // An anchor of another track changes nothing.
        engine.command(AnalysisCommand::SetSpectrogramViewAnchor {
            track_token: 2,
            center_seconds: None,
        });
        let generation = engine.spectrogram_decode_generation.load(Ordering::Relaxed);
        let resets = ring.resets;
        take_for(&events, &mut ring, Duration::from_millis(300));
        assert_eq!(ring.resets, resets);
        assert_eq!(
            engine.spectrogram_decode_generation.load(Ordering::Relaxed),
            generation
        );

        // Following the playhead again decodes its view, and nothing of the
        // moved view's session lands after the refill's reset.
        engine.command(AnalysisCommand::SetSpectrogramViewAnchor {
            track_token: 1,
            center_seconds: None,
        });
        fill_ring_until(
            &events,
            &mut ring,
            "the playhead's view was not refilled",
            |ring| ring.generation > generation && ring.covers(0, moved_view_column(24.0)),
        );
        assert_eq!(ring.first(), Some(0), "{:?}", ring.columns);
        assert_eq!(ring.columns.len(), 1, "{:?}", ring.columns);
        drop(engine);
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// The columns the UI's ring holds of a centered view that a pan keeps:
    /// every column taken of the newest session, kept across its resets, as
    /// a refill of the same track keeps them.
    #[derive(Default)]
    struct HeldColumns {
        spans: Vec<(u64, u64)>,
        generation: u64,
        /// The session and the end of the last chunk of columns taken
        /// since the last reset.
        run_end: Option<(u64, u64)>,
        /// A column that the count of the columns sent, which a restart
        /// reads for where the ring's columns end, has reached: the start of
        /// the last chunk taken that went on from the one before it, of its
        /// session, since the last reset. The worker publishes the count as
        /// it sends each chunk, so before it sent that one, the count was as
        /// far as its start.
        counted_to: u64,
    }

    impl HeldColumns {
        fn add(&mut self, first: u64, end: u64) {
            self.spans.push((first, end));
            self.spans.sort_unstable();
            let mut merged: Vec<(u64, u64)> = Vec::with_capacity(self.spans.len());
            for &(first, last) in &self.spans {
                match merged.last_mut() {
                    Some(previous) if first <= previous.1 => previous.1 = previous.1.max(last),
                    _ => merged.push((first, last)),
                }
            }
            self.spans = merged;
        }

        fn covers(&self, left: u64, right: u64) -> bool {
            self.spans
                .iter()
                .any(|&(first, last)| first <= left && last >= right)
        }

        /// Where the held columns that reach `right` start: the end of what
        /// a view ending at `right` lacks of them on its left.
        fn start_of_run_to(&self, right: u64) -> u64 {
            self.spans
                .iter()
                .find(|&&(first, last)| first < right && last >= right)
                .map_or(right, |&(first, _)| first)
        }

        /// Where the held columns from `left` end: the start of what a view
        /// starting at `left` lacks of them on its right.
        fn end_of_run_from(&self, left: u64) -> u64 {
            self.spans
                .iter()
                .find(|&&(first, last)| first <= left && last > left)
                .map_or(left, |&(_, last)| last)
        }
    }

    /// An engine as [`moved_view_engine_on`] makes, `width` pixels wide.
    fn moved_view_engine_of_width(
        path: &Path,
        width: u32,
    ) -> (AnalysisEngine, Receiver<AnalysisEvent>) {
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(
            SpectrogramDisplayMode::Centered,
        ));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(width));
        engine.command(AnalysisCommand::SetTrack {
            path: path.to_path_buf(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::PositionUpdate(0.0));
        (engine, events)
    }

    /// Drags a centered view `width` pixels wide from `from` seconds of a
    /// 600 s track, `step` seconds a move (later in time for a positive
    /// one), `steps` times, past where its sessions' windows end: each time
    /// a move uncovers columns of the view and a session is reset for it,
    /// the columns it uncovers come first, before any of those the view
    /// shows already is decoded again, so that the view fills while the
    /// drag goes on, from the side the drag uncovers. Only the columns of
    /// the last chunk taken before a move may come again first: the count
    /// the restart reads lacks them while the worker, which counts a chunk
    /// once it has sent it, has yet to.
    fn pan_decodes_the_columns_it_uncovers_first(width: u32, from: f64, step: f64, steps: i32) {
        // 8 kHz at zoom 1: 46.78 columns a second.
        let path = write_engine_test_wave(600, 8_000);
        let (engine, events) = moved_view_engine_of_width(&path, width);
        let half = f64::from(width) * 171.0 / 8_000.0 / 2.0;
        let view = |center: f64| {
            (
                moved_view_column(center - half),
                moved_view_column(center + half),
            )
        };
        let mut held = HeldColumns::default();
        let mut resets_for_uncovered = 0;
        // Takes the chunks until the view centred on `center` is held. Of
        // every session from the first reset on, while the view lacks the
        // columns `gap`, none may lie wholly on the side of the gap that
        // the view held already: right of it after a move back, and left of
        // it after a move on, unless it starts where the count the restart
        // read may not have reached (see `HeldColumns::counted_to`).
        let mut fill = |held: &mut HeldColumns, center: f64, gap: Option<(u64, u64)>| {
            let (left, right) = view(center);
            let counted_to = held.counted_to;
            let deadline = std::time::Instant::now() + Duration::from_secs(30);
            let mut reset_seen = false;
            while !held.covers(left, right) {
                let wait = deadline.saturating_duration_since(std::time::Instant::now());
                let chunk = match events.recv_timeout(wait) {
                    Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => chunk,
                    Ok(AnalysisEvent::WorkerFailed(error)) => panic!("{error}"),
                    Ok(_) => continue,
                    Err(error) => panic!(
                        "width {width}: the view at {center} s was not filled: {error}; \
                         held {:?}",
                        held.spans
                    ),
                };
                // The UI drops the columns of a session older than the
                // newest, and the analysis thread's own reset.
                if chunk.generation == 0 || chunk.generation < held.generation {
                    continue;
                }
                held.generation = chunk.generation;
                if chunk.buffer_reset {
                    held.run_end = None;
                    held.counted_to = 0;
                }
                if chunk.buffer_reset && chunk.bins_per_column > 0 {
                    reset_seen = true;
                }
                if chunk.column_count == 0 {
                    continue;
                }
                let first = u64::from(chunk.start_column_index);
                let end = first + u64::from(chunk.column_count);
                if let Some((gap_first, gap_end)) = gap.filter(|_| reset_seen) {
                    let held_side = if step > 0.0 {
                        end <= gap_first && first < counted_to
                    } else {
                        first >= gap_end
                    };
                    assert!(
                        !held_side,
                        "width {width}: the view at {center} s, which lacks the columns \
                         {gap_first}..{gap_end}, was sent {first}..{end} of those it shows \
                         first, which the count, at {counted_to}, had; held {:?}",
                        held.spans
                    );
                }
                if held.run_end == Some((chunk.generation, first)) {
                    held.counted_to = first;
                }
                held.run_end = Some((chunk.generation, end));
                held.add(first, end);
            }
            // A move back uncovers columns left of where the session
            // starts, and only a reset brings them.
            assert!(
                step > 0.0 || gap.is_none() || reset_seen,
                "width {width}: the view at {center} s filled without a reset"
            );
            if gap.is_some() && reset_seen {
                resets_for_uncovered += 1;
            }
        };
        engine.command(AnalysisCommand::SetSpectrogramViewAnchor {
            track_token: 1,
            center_seconds: Some(from),
        });
        fill(&mut held, from, None);
        for move_index in 1..=steps {
            let center = step.mul_add(f64::from(move_index), from);
            engine.command(AnalysisCommand::SetSpectrogramViewAnchor {
                track_token: 1,
                center_seconds: Some(center),
            });
            let (left, right) = view(center);
            let gap = if step > 0.0 {
                Some((held.end_of_run_from(left), right))
            } else {
                Some((left, held.start_of_run_to(right)))
            }
            .filter(|(gap_first, gap_end)| gap_first < gap_end);
            fill(&mut held, center, gap);
        }
        // The drag reset its sessions for views it uncovered.
        assert!(
            resets_for_uncovered > 0,
            "width {width}: no move reset a session for columns it uncovered"
        );
        drop(engine);
        std::fs::remove_file(path).expect("remove fixture");
    }

    /// A middle-drag that pans a centered view back in time, across several
    /// of its sessions' windows, in the pane and in the wider full-screen
    /// view: each time it moves the view, the columns it uncovers on the
    /// left come first, so that the view fills while the drag goes on, from
    /// its columns' side (#830).
    #[test]
    fn a_pan_back_decodes_the_columns_it_uncovers_first() {
        // From 300 s to before 300 s less two full-screen views, 2.5 s a
        // move: past where each session starts, 2 s left of its view.
        pan_decodes_the_columns_it_uncovers_first(1_165, 300.0, -2.5, 24);
        pan_decodes_the_columns_it_uncovers_first(3_440, 300.0, -2.5, 64);
    }

    /// The mirror of [`a_pan_back_decodes_the_columns_it_uncovers_first`]:
    /// a drag on, later in time, uncovers the right of the view, and those
    /// columns come first, not after the left and the middle that the UI's
    /// ring shows still.
    #[test]
    fn a_pan_on_decodes_the_columns_it_uncovers_first() {
        // From 100 s, 2.5 s a move: past where each session's window ends,
        // and past where the first session decodes to before it parks
        // (twice the view and 10 s past the furthest view it takes, which
        // is in its window), even if it takes no move until the drag is
        // over, as a busy analysis thread may: the drag then still uncovers
        // columns that only a newer session sends (#873).
        pan_decodes_the_columns_it_uncovers_first(1_165, 100.0, 2.5, 48);
        pan_decodes_the_columns_it_uncovers_first(3_440, 100.0, 2.5, 108);
    }

    /// The channels of an analysis thread's state under test, at its
    /// defaults: 48 kHz, a 1920-pixel view at zoom 1, 40.96 s wide.
    struct AnchorHarness {
        event_tx: Sender<AnalysisEvent>,
        spectrogram_cmd_tx: Sender<SpectrogramWorkerCommand>,
        commands: Receiver<SpectrogramWorkerCommand>,
        waveform_job_tx: Sender<WaveformDecodeJob>,
        waveform_decode_active_token: AtomicU64,
        spectrogram_decode_generation: AtomicU64,
        spectrogram_decode_columns_produced: AtomicU64,
        spectrogram_track_length: PublishedTrackLength,
    }

    impl AnchorHarness {
        fn new() -> Self {
            let (event_tx, _) = unbounded();
            let (spectrogram_cmd_tx, commands) = unbounded();
            let (waveform_job_tx, _) = unbounded();
            Self {
                event_tx,
                spectrogram_cmd_tx,
                commands,
                waveform_job_tx,
                waveform_decode_active_token: AtomicU64::new(0),
                spectrogram_decode_generation: AtomicU64::new(1),
                spectrogram_decode_columns_produced: AtomicU64::new(0),
                spectrogram_track_length: PublishedTrackLength::default(),
            }
        }

        fn ctx(&self) -> AnalysisContext<'_> {
            AnalysisContext {
                event_tx: &self.event_tx,
                waveform_job_tx: &self.waveform_job_tx,
                waveform_decode_active_token: &self.waveform_decode_active_token,
                spectrogram_cmd_tx: &self.spectrogram_cmd_tx,
                spectrogram_decode_generation: &self.spectrogram_decode_generation,
                spectrogram_decode_columns_produced: &self.spectrogram_decode_columns_produced,
                spectrogram_track_length: &self.spectrogram_track_length,
            }
        }

        /// The commands sent to the worker since the last call.
        fn sent(&self) -> Vec<SpectrogramWorkerCommand> {
            self.commands.try_iter().collect()
        }
    }

    /// A centered view of track 3, whose session started at the track's
    /// start and decodes it, with the playhead at 10 s.
    fn centered_state_at_10_seconds() -> AnalysisRuntimeState {
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_token = 3;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.worker_file = state.active_track_path.clone();
        state.spectrogram_session_start = 0.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();
        state.last_spectrogram_position = 10.0;
        state
    }

    fn anchor(track_token: u64, center_seconds: Option<f64>) -> AnalysisCommand {
        AnalysisCommand::SetSpectrogramViewAnchor {
            track_token,
            center_seconds,
        }
    }

    #[test]
    fn a_moved_view_within_the_sessions_window_is_left_to_the_session() {
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        assert!(matches!(
            harness.sent().as_slice(),
            [SpectrogramWorkerCommand::SetViewAnchor { anchor_seconds: Some(seconds) }]
                if (*seconds - 40.0).abs() < f64::EPSILON
        ));
        // The same anchor again changes nothing.
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        assert!(harness.sent().is_empty());
        // Following the playhead again.
        state.handle_command(anchor(3, None), &harness.ctx());
        assert!(matches!(
            harness.sent().as_slice(),
            [SpectrogramWorkerCommand::SetViewAnchor {
                anchor_seconds: None
            }]
        ));
        assert_eq!(state.spectrogram_view_anchor, None);
    }

    #[test]
    fn an_anchor_of_another_track_or_of_a_rolling_view_is_ignored() {
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        state.handle_command(anchor(2, Some(40.0)), &harness.ctx());
        assert!(harness.sent().is_empty());
        assert_eq!(state.spectrogram_view_anchor, None);
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        assert!(harness.sent().is_empty());
        assert_eq!(state.spectrogram_view_anchor, None);
    }

    #[test]
    fn a_view_moved_out_of_the_sessions_window_restarts_it_around_the_view() {
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        let expected_start = state.spectrogram_restart_start_seconds(300.0, &harness.ctx());
        assert!(
            (expected_start - (300.0 - 20.48 - 2.0)).abs() < 0.05,
            "{expected_start}"
        );
        for (center, generation) in [(300.0, 2), (600.0, 3)] {
            state.handle_command(anchor(3, Some(center)), &harness.ctx());
            let sent = harness.sent();
            let [SpectrogramWorkerCommand::NewTrack {
                generation: sent_generation,
                start_seconds,
                target_position_seconds,
                view_anchor,
                clear_history_on_reset,
                handoff,
                ..
            }] = sent.as_slice()
            else {
                panic!("no restart for {center}: {sent:?}");
            };
            assert_eq!(*sent_generation, generation, "{center}");
            let expected_start = state.spectrogram_restart_start_seconds(center, &harness.ctx());
            assert!((start_seconds - expected_start).abs() < 1e-9, "{center}");
            // The playhead stays where playback is.
            assert!((target_position_seconds - 10.0).abs() < f64::EPSILON);
            assert_eq!(*view_anchor, Some(center));
            // The old session's columns end at once, and the UI keeps those
            // of the track that the new session's window covers until the
            // session replaces them: a refill does not blank what the one
            // before drew.
            assert!(!*clear_history_on_reset);
            assert!(
                matches!(handoff.prelude.as_slice(), [chunk]
                    if chunk.buffer_reset && !chunk.clear_history && chunk.bins_per_column == 0),
                "{handoff:?}"
            );
            // The newer session makes the older one's columns stale.
            assert_eq!(
                harness
                    .spectrogram_decode_generation
                    .load(Ordering::Relaxed),
                generation
            );
            // The session decodes from there on.
            state.spectrogram_session_start = *start_seconds;
        }
    }

    /// A restart for a view the user moved tells the session where the
    /// columns the UI's ring holds from its start on end, so that it
    /// decodes those the ring lacks first: after a move on, the right of
    /// the view; after a move back, nothing, as the ring lacks the columns
    /// from the session's start on (#830).
    #[test]
    fn a_restart_for_a_moved_view_hands_on_where_the_rings_columns_end() {
        // 46.875 columns a second at 48 kHz. The session sent its columns
        // from 60 s to 180 s, and the ring keeps them.
        let ring_end_of = |center: f64, produced: u64, full: bool| {
            let harness = AnchorHarness::new();
            let mut state = centered_state_at_10_seconds();
            state.snapshot.sample_rate_hz = 48_000;
            state.spectrogram_session_start = 60.0;
            harness
                .spectrogram_decode_columns_produced
                .store(produced, Ordering::Relaxed);
            let backpressured = Backpressured(harness.event_tx.clone());
            let ctx = AnalysisContext {
                event_tx: if full {
                    &backpressured
                } else {
                    &harness.event_tx
                },
                ..harness.ctx()
            };
            state.handle_command(anchor(3, Some(center)), &ctx);
            let sent = harness.sent();
            let [SpectrogramWorkerCommand::NewTrack {
                start_seconds,
                clear_history_on_reset: false,
                handoff,
                ..
            }] = sent.as_slice()
            else {
                panic!("no restart for {center}: {sent:?}");
            };
            (*start_seconds, handoff.ring_end_seconds)
        };
        let ring_end = |center: f64, produced: u64| ring_end_of(center, produced, false);
        // Moved on past the session's window: it starts 22.48 s left of
        // the view's middle, in the columns the ring holds.
        let (start, end) = ring_end(170.0, 8_438);
        assert!((start - 147.52).abs() < 0.05, "{start}");
        let end = end.expect("the ring holds the columns from the start");
        assert!((end - 180.0).abs() < 0.05, "{end}");
        // Further on than the ring holds: from the session's start on.
        assert_eq!(ring_end(210.0, 8_438).1, None);
        // Moved back before the session's start.
        assert_eq!(ring_end(30.0, 8_438).1, None);
        // With the spectral stream full, the chunks waiting there, which
        // the count has, never reach the ring.
        assert_eq!(ring_end_of(170.0, 8_438, true).1, None);
    }

    #[test]
    fn a_refill_clears_the_columns_unless_they_are_the_tracks_own() {
        type Prepare = fn(&mut AnalysisRuntimeState);
        fn next() -> Option<PathBuf> {
            Some(PathBuf::from("/tmp/next.flac"))
        }
        let cases: [(&str, Prepare, bool); 5] = [
            // A session that ended has left the track's columns as they
            // were.
            ("ended", |state| state.worker_file = None, true),
            // On a continued timeline, the columns are counted from an
            // earlier file's start; a worker that goes on, or may go on, to
            // another file sends that file's columns under the active
            // track's token.
            (
                "continued",
                |state| state.spectrogram_position_offset = 180.0,
                false,
            ),
            (
                "continuing",
                |state| state.worker_continuation = next(),
                false,
            ),
            ("other file", |state| state.worker_file = next(), false),
            (
                "staged",
                |state| state.staged_continuation_path = next(),
                false,
            ),
        ];
        for (name, prepare, keeps) in cases {
            let harness = AnchorHarness::new();
            let mut state = centered_state_at_10_seconds();
            prepare(&mut state);
            state.handle_command(anchor(3, Some(300.0)), &harness.ctx());
            let sent = harness.sent();
            let Some(SpectrogramWorkerCommand::NewTrack {
                clear_history_on_reset,
                handoff,
                ..
            }) = sent
                .iter()
                .find(|command| matches!(command, SpectrogramWorkerCommand::NewTrack { .. }))
            else {
                panic!("{name}: no restart: {sent:?}");
            };
            assert_eq!(*clear_history_on_reset, !keeps, "{name}");
            // A ring that is cleared holds no columns to decode on from.
            assert!(keeps || handoff.ring_end_seconds.is_none(), "{name}");
            assert!(
                matches!(handoff.prelude.as_slice(), [chunk]
                    if chunk.buffer_reset && chunk.clear_history != keeps),
                "{name}: {handoff:?}"
            );
        }
    }

    #[test]
    fn a_seek_keeps_a_moved_view_and_restarts_judge_by_it() {
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        harness.sent();
        // The plot's own seek, far outside the session's window: the view
        // stays, and the session judges by it.
        state.handle_command(AnalysisCommand::SeekPosition(500.0), &harness.ctx());
        assert!(matches!(
            harness.sent().as_slice(),
            [SpectrogramWorkerCommand::Seek { position_seconds }] if *position_seconds == 500.0
        ));
        assert_eq!(state.spectrogram_view_anchor, Some(40.0));
        // A zoom's restart starts around the view, with it.
        state.handle_command(
            AnalysisCommand::SetSpectrogramZoomLevel(2.0),
            &harness.ctx(),
        );
        let expected_start = state.spectrogram_restart_start_seconds(40.0, &harness.ctx());
        let sent = harness.sent();
        assert!(
            sent.iter().any(|command| matches!(
                command,
                SpectrogramWorkerCommand::NewTrack {
                    start_seconds,
                    target_position_seconds,
                    view_anchor: Some(anchor),
                    ..
                } if (*start_seconds - expected_start).abs() < 1e-9
                    && *target_position_seconds == 500.0
                    && *anchor == 40.0
            )),
            "{sent:?}"
        );
    }

    #[test]
    fn a_track_change_or_a_restart_follows_the_playhead_again() {
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        state.handle_command(
            AnalysisCommand::RestartCurrentTrack {
                position_seconds: 0.0,
                clear_history: true,
            },
            &harness.ctx(),
        );
        assert_eq!(state.spectrogram_view_anchor, None);
        assert!(harness.sent().iter().any(|command| matches!(
            command,
            SpectrogramWorkerCommand::NewTrack {
                view_anchor: None,
                ..
            }
        )));

        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        assert_eq!(state.spectrogram_view_anchor, Some(40.0));
        state.handle_command(
            AnalysisCommand::SetTrack {
                path: PathBuf::from("/tmp/next.flac"),
                reset_spectrogram: true,
                track_token: 4,
                gapless: false,
            },
            &harness.ctx(),
        );
        assert_eq!(state.spectrogram_view_anchor, None);
        assert!(harness.sent().iter().all(|command| !matches!(
            command,
            SpectrogramWorkerCommand::NewTrack {
                view_anchor: Some(_),
                ..
            }
        )));
    }

    #[test]
    fn a_switch_to_rolling_while_moved_restarts_at_the_playhead() {
        // The UI follows the playhead again before it switches: the
        // session, which may take both together, has its columns around
        // the view still.
        for follows_first in [false, true] {
            let harness = AnchorHarness::new();
            let mut state = centered_state_at_10_seconds();
            // In the session's window: following again goes to the worker.
            state.last_spectrogram_position = 50.0;
            state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
            if follows_first {
                state.handle_command(anchor(3, None), &harness.ctx());
                assert!(matches!(
                    harness.sent().as_slice(),
                    [
                        SpectrogramWorkerCommand::SetViewAnchor { .. },
                        SpectrogramWorkerCommand::SetViewAnchor {
                            anchor_seconds: None
                        }
                    ]
                ));
            }
            harness.sent();
            state.handle_command(
                AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Rolling),
                &harness.ctx(),
            );
            assert!(
                harness.sent().iter().any(|command| matches!(
                    command,
                    SpectrogramWorkerCommand::NewTrack {
                        view_anchor: None,
                        display_mode: SpectrogramDisplayMode::Rolling,
                        ..
                    }
                )),
                "follows first: {follows_first}"
            );
        }
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        state.last_spectrogram_position = 100.0;
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        harness.sent();
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Rolling),
            &harness.ctx(),
        );
        assert_eq!(state.spectrogram_view_anchor, None);
        let sent = harness.sent();
        let [SpectrogramWorkerCommand::SetDisplayMode(SpectrogramDisplayMode::Rolling), SpectrogramWorkerCommand::NewTrack {
            start_seconds,
            target_position_seconds,
            view_anchor: None,
            display_mode: SpectrogramDisplayMode::Rolling,
            ..
        }] = sent.as_slice()
        else {
            panic!("no rolling session at the playhead: {sent:?}");
        };
        // A view of history before the playhead, as when a rolling view
        // is shown again.
        let history = state.centered_margin_seconds() - 2.0;
        assert!((start_seconds - (100.0 - history)).abs() < 1e-9);
        assert!((target_position_seconds - 100.0).abs() < f64::EPSILON);

        // A centered view told it is centered again stays where it was
        // moved, and following the playhead again reaches the worker.
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &harness.ctx(),
        );
        state.handle_command(anchor(3, Some(40.0)), &harness.ctx());
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &harness.ctx(),
        );
        assert_eq!(state.spectrogram_view_anchor, Some(40.0));
        harness.sent();
        state.handle_command(anchor(3, None), &harness.ctx());
        assert!(harness.sent().iter().any(|command| matches!(
            command,
            SpectrogramWorkerCommand::SetViewAnchor {
                anchor_seconds: None
            } | SpectrogramWorkerCommand::NewTrack {
                view_anchor: None,
                ..
            }
        )));
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Rolling),
            &harness.ctx(),
        );
        harness.sent();

        // Without a moved view, the session goes on as it is.
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &harness.ctx(),
        );
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Rolling),
            &harness.ctx(),
        );
        assert!(harness
            .sent()
            .iter()
            .all(|command| matches!(command, SpectrogramWorkerCommand::SetDisplayMode(_))));
    }

    #[test]
    fn a_view_moved_while_the_stream_is_full_restarts_the_session() {
        // The worker would read the anchor, and its seek's reset reach the
        // UI, only after the chunks waiting drain: a new session makes them
        // stale instead.
        let harness = AnchorHarness::new();
        let mut state = centered_state_at_10_seconds();
        let full = Backpressured(harness.event_tx.clone());
        let ctx = AnalysisContext {
            event_tx: &full,
            ..harness.ctx()
        };
        state.handle_command(anchor(3, Some(40.0)), &ctx);
        assert!(matches!(
            harness.sent().as_slice(),
            [SpectrogramWorkerCommand::NewTrack {
                view_anchor: Some(_),
                ..
            }]
        ));
    }

    #[test]
    fn emit_snapshot_respects_force_and_waveform_dirty() {
        let (tx, rx) = unbounded::<AnalysisEvent>();
        let snapshot = AnalysisSnapshot {
            waveform_peaks: vec![0.1, 0.2],
            waveform_coverage_seconds: 0.0,
            waveform_complete: true,
            waveform_ends_early: false,
            sample_rate_hz: 48_000,
            track_token: 0,
        };
        let mut pending_channels = Vec::<AnalysisSpectrogramChannel>::new();
        let mut waveform_dirty = true;
        let mut last_emit = std::time::Instant::now() - Duration::from_secs(1);

        emit_snapshot(
            &tx,
            &snapshot,
            &mut pending_channels,
            &mut waveform_dirty,
            &mut last_emit,
            true,
        );
        let evt = rx.try_recv().expect("snapshot event");
        match evt {
            AnalysisEvent::Snapshot(s) => assert_eq!(s.waveform_peaks, vec![0.1, 0.2]),
            _ => panic!("unexpected event variant"),
        }
    }

    #[test]
    fn a_deactivation_publishes_the_generation_its_stale_chunks_stay_within() {
        // The frontend frees the panes it hides and, once shown again, must
        // take only the session that showing them starts: every chunk that
        // reaches it after the deactivation is published is no newer than
        // its generation, and the session after reactivation is newer.
        let path = write_engine_test_wave(4, 48_000);
        let generation = Arc::new(AtomicU64::new(0));
        let stops = Arc::new(SpectrogramStops::default());
        let (spectral_tx, spectral_rx) = crossbeam_channel::unbounded();
        let (engine, _) =
            AnalysisEngine::new_with_spectrogram_output(Some(SpectrogramOutputRoute {
                sender: spectral_tx,
                generation: Arc::clone(&generation),
                stops: Arc::clone(&stops),
            }));
        let next_chunk = || match spectral_rx.recv_timeout(Duration::from_secs(5)) {
            Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => chunk,
            other => panic!("expected a spectral chunk, got {other:?}"),
        };
        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        let first = next_chunk();
        assert!(first.generation > 0);
        assert_eq!(stops.load(), (0, 0));

        // A seek just before it, as Repeat-One or a click would make.
        engine.command(AnalysisCommand::SeekPosition(2.0));
        engine.command(AnalysisCommand::SetSpectrogramActive(false));
        let deadline = std::time::Instant::now() + Duration::from_secs(5);
        while stops.load().0 == 0 {
            assert!(
                std::time::Instant::now() < deadline,
                "deactivation not published"
            );
            std::thread::sleep(Duration::from_millis(1));
        }
        let (count, stop_generation) = stops.load();
        assert_eq!(count, 1);
        assert!(stop_generation > first.generation);
        std::thread::sleep(Duration::from_millis(100));
        while let Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) = spectral_rx.try_recv() {
            assert!(
                chunk.generation < stop_generation,
                "chunk after the stop is not stale"
            );
        }

        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        let fresh = next_chunk();
        assert!(fresh.generation > stop_generation);
        assert!(fresh.buffer_reset);
        assert_eq!(stops.load(), (1, stop_generation));

        engine.command(AnalysisCommand::SetSpectrogramActive(false));
        let deadline = std::time::Instant::now() + Duration::from_secs(5);
        while stops.load().0 == 1 {
            assert!(
                std::time::Instant::now() < deadline,
                "second deactivation not published"
            );
            std::thread::sleep(Duration::from_millis(1));
        }
        assert!(stops.load().1 > fresh.generation);
        drop(engine);
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn seek_and_stop_restart_a_backpressured_spectral_stream() {
        let path = write_engine_test_wave(2, 48_000);
        let generation = Arc::new(AtomicU64::new(0));
        let (spectral_tx, spectral_rx) = crossbeam_channel::bounded(1);
        let (engine, _) =
            AnalysisEngine::new_with_spectrogram_output(Some(SpectrogramOutputRoute {
                sender: spectral_tx,
                generation: Arc::clone(&generation),
                stops: Arc::default(),
            }));
        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        let deadline = std::time::Instant::now() + Duration::from_secs(2);
        while spectral_rx.is_empty() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::sleep(Duration::from_millis(1));
        }
        for command in [
            AnalysisCommand::SeekPosition(0.5),
            AnalysisCommand::SetSpectrogramActive(false),
            AnalysisCommand::SetSpectrogramActive(true),
            AnalysisCommand::RestartCurrentTrack {
                position_seconds: 0.0,
                clear_history: true,
            },
        ] {
            let previous = generation.load(Ordering::Relaxed);
            engine.command(command);
            let deadline = std::time::Instant::now() + Duration::from_secs(2);
            while generation.load(Ordering::Relaxed) <= previous {
                assert!(
                    std::time::Instant::now() < deadline,
                    "reset must interrupt backpressure"
                );
                std::thread::sleep(Duration::from_millis(1));
            }
        }
        drop(spectral_rx);
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn waveform_completion_publishes_without_playback_pcm_and_rejects_stale_jobs() {
        let mut state = AnalysisRuntimeState::new();
        state.active_track_token = 2;
        let (tx, rx) = unbounded();
        state.handle_waveform_progress(1, done(vec![0.8; 12], 1.0, true), &tx);
        assert!(rx.try_recv().is_err());
        state.handle_waveform_progress(2, done(vec![0.5; 12], 1.0, true), &tx);
        let AnalysisEvent::Snapshot(snapshot) = rx.try_recv().expect("completion without PCM wake")
        else {
            panic!("expected snapshot");
        };
        assert!(snapshot.waveform_complete);
        assert_eq!(snapshot.waveform_peaks, vec![0.5; 12]);
    }

    #[test]
    fn reset_spectrogram_state_clears_pending_position_suppression() {
        let mut state = AnalysisRuntimeState::new();
        state.suppress_next_spectrogram_position_update = true;

        state.reset_spectrogram_state();

        assert!(
            !state.suppress_next_spectrogram_position_update,
            "stale centered-seek suppression must not survive a reset"
        );
    }

    #[test]
    fn gapless_track_change_starts_seamless_new_session_immediately() {
        let mut state = AnalysisRuntimeState::new();
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        // Gapless track change now sends ContinueWithFile, not NewTrack.
        successor_probed(&mut state, "/tmp/next.flac");
        state.handle_track_change(PathBuf::from("/tmp/next.flac"), false, true, 9, &ctx);

        let cmd = spectrogram_cmd_rx
            .recv_timeout(Duration::from_millis(50))
            .expect("spectrogram command");
        match cmd {
            SpectrogramWorkerCommand::ContinueWithFile {
                track_token, path, ..
            } => {
                assert_eq!(track_token, 9);
                assert_eq!(path, PathBuf::from("/tmp/next.flac"));
            }
            other => panic!("expected ContinueWithFile, got {other:?}"),
        }
        // Generation must NOT have been incremented.
        assert_eq!(spectrogram_decode_generation.load(Ordering::Relaxed), 0);
    }

    #[test]
    fn non_gapless_track_change_sends_new_track() {
        let mut state = AnalysisRuntimeState::new();
        state.suppress_next_spectrogram_position_update = true;
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        // Non-gapless (gapless=false) must send NewTrack.
        state.handle_track_change(PathBuf::from("/tmp/track.flac"), false, false, 5, &ctx);

        let cmd = spectrogram_cmd_rx
            .recv_timeout(Duration::from_millis(50))
            .expect("spectrogram command");
        match cmd {
            SpectrogramWorkerCommand::NewTrack {
                emit_initial_reset,
                clear_history_on_reset,
                ..
            } => {
                assert!(emit_initial_reset);
                assert!(!clear_history_on_reset);
            }
            other => panic!("expected NewTrack, got {other:?}"),
        }
        // Generation must have been incremented.
        assert_eq!(spectrogram_decode_generation.load(Ordering::Relaxed), 1);
        assert!(
            !state.suppress_next_spectrogram_position_update,
            "track changes must clear stale centered-seek suppression"
        );
    }

    /// The `NewTrack` the worker was sent last, past the other commands.
    fn last_new_track(commands: &Receiver<SpectrogramWorkerCommand>) -> SpectrogramWorkerCommand {
        commands
            .try_iter()
            .filter(|cmd| matches!(cmd, SpectrogramWorkerCommand::NewTrack { .. }))
            .last()
            .expect("a NewTrack")
    }

    /// The same file played again from its start in a centered view, as a
    /// double-click on the playing row plays it: the session that follows
    /// hands the columns on screen over to the new play and keeps them,
    /// rather than starting from a cleared view, which went black and
    /// filled again from the left. Another file, and a rolling view, whose
    /// history starts again, still start afresh.
    #[test]
    fn replaying_the_active_file_hands_its_columns_over() {
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };
        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let fresh = |cmd: SpectrogramWorkerCommand, token: u64| match cmd {
            SpectrogramWorkerCommand::NewTrack {
                track_token,
                clear_history_on_reset,
                handoff,
                ..
            } => {
                assert_eq!(track_token, token);
                assert!(clear_history_on_reset);
                assert!(handoff
                    .prelude
                    .iter()
                    .all(|chunk| chunk.replaces_token == 0));
            }
            other => panic!("expected NewTrack, got {other:?}"),
        };

        state.handle_track_change(a.clone(), true, false, 1, &ctx);
        fresh(last_new_track(&spectrogram_cmd_rx), 1);

        // Played again (natural advances, as Repeat-One's that are not
        // gapless, too).
        for (manual, token) in [(true, 2), (false, 3)] {
            state.handle_track_change(a.clone(), manual, false, token, &ctx);
            match last_new_track(&spectrogram_cmd_rx) {
                SpectrogramWorkerCommand::NewTrack {
                    track_token,
                    path,
                    start_seconds,
                    emit_initial_reset,
                    clear_history_on_reset,
                    handoff,
                    ..
                } => {
                    assert_eq!((track_token, path.as_path()), (token, a.as_path()));
                    assert!(start_seconds.abs() < f64::EPSILON);
                    assert!(emit_initial_reset && !clear_history_on_reset);
                    // The hand-over first, then the refill's reset, which
                    // keeps the columns.
                    let [hand_over, keep] = handoff.prelude.as_slice() else {
                        panic!("expected a hand-over and a reset: {:?}", handoff.prelude);
                    };
                    // The columns of every play of the file since its
                    // first, as the UI may not have had the refill of the
                    // play before.
                    assert_eq!(
                        (hand_over.track_token, hand_over.replaces_token),
                        (token, 1)
                    );
                    assert!(hand_over.column_count == 0 && !hand_over.buffer_reset);
                    assert!(!hand_over.clear_history);
                    assert_eq!((keep.track_token, keep.replaces_token), (token, 0));
                    assert!(keep.buffer_reset && !keep.clear_history);
                }
                other => panic!("expected NewTrack, got {other:?}"),
            }
        }

        state.handle_track_change(b.clone(), true, false, 4, &ctx);
        fresh(last_new_track(&spectrogram_cmd_rx), 4);
        // Another file's plays start from its own first.
        state.handle_track_change(b.clone(), true, false, 5, &ctx);
        match last_new_track(&spectrogram_cmd_rx) {
            SpectrogramWorkerCommand::NewTrack { handoff, .. } => {
                assert_eq!(
                    handoff.prelude.first().map(|chunk| chunk.replaces_token),
                    Some(4)
                );
            }
            other => panic!("expected NewTrack, got {other:?}"),
        }

        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.handle_track_change(b, true, false, 6, &ctx);
        fresh(last_new_track(&spectrogram_cmd_rx), 6);
    }

    #[test]
    fn clear_early_continuation_sends_cancel_and_clears_path() {
        let mut state = AnalysisRuntimeState::new();
        state.staged_continuation_path = Some(PathBuf::from("/tmp/next.flac"));

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.clear_early_continuation(&ctx);
        assert!(state.staged_continuation_path.is_none());
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(matches!(
            cmd,
            SpectrogramWorkerCommand::CancelPendingContinue
        ));
    }

    #[test]
    fn hidden_spectrogram_worker_produces_data_after_repeated_resume() {
        for mode in [
            SpectrogramDisplayMode::Rolling,
            SpectrogramDisplayMode::Centered,
        ] {
            let paths = [0, 1].map(|index| {
                std::env::temp_dir().join(format!(
                    "ferrous-resume-{}-{mode:?}-{index}.mp3",
                    std::process::id()
                ))
            });
            for path in &paths {
                std::fs::write(path, include_bytes!("fixtures/seek-tone.mp3")).unwrap();
            }
            // A single output slot also exercises cancellation while the producer
            // is backpressured, not just the idle/EOF path.
            let (tx, rx) = crossbeam_channel::bounded(1);
            let (engine, _) =
                AnalysisEngine::new_with_spectrogram_output(Some(SpectrogramOutputRoute {
                    sender: tx,
                    generation: Arc::new(AtomicU64::new(0)),
                    stops: Arc::default(),
                }));
            engine.command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
            let mut previous_generation = 0;
            for token in 1..=4 {
                engine.command(AnalysisCommand::SetSpectrogramActive(false));
                engine.command(AnalysisCommand::SetTrack {
                    path: paths[usize::try_from(token % 2).unwrap()].clone(),
                    reset_spectrogram: true,
                    track_token: token,
                    gapless: false,
                });
                engine.command(AnalysisCommand::SeekPosition(0.25));
                engine.command(AnalysisCommand::SetSpectrogramActive(true));
                let deadline = std::time::Instant::now() + Duration::from_secs(2);
                loop {
                    assert!(
                        std::time::Instant::now() < deadline,
                        "{mode:?}: worker did not resume for track {token}"
                    );
                    if let Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) =
                        rx.recv_timeout(Duration::from_millis(20))
                    {
                        if chunk.track_token == token && chunk.column_count > 0 {
                            assert!(chunk.generation > previous_generation);
                            previous_generation = chunk.generation;
                            break;
                        }
                    }
                }
            }
            engine.command(AnalysisCommand::SetSpectrogramActive(false));
            for path in paths {
                std::fs::remove_file(path).unwrap();
            }
        }
    }

    #[test]
    fn hidden_spectrogram_resumes_latest_track_and_position_in_both_modes() {
        let path = write_engine_test_wave(1, 16_000);
        for mode in [
            SpectrogramDisplayMode::Rolling,
            SpectrogramDisplayMode::Centered,
        ] {
            let mut state = AnalysisRuntimeState::new();
            state.display_mode = mode;
            let (event_tx, _) = unbounded::<AnalysisEvent>();
            let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
            let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
            let waveform_decode_active_token = AtomicU64::new(0);
            let spectrogram_decode_generation = AtomicU64::new(0);
            let spectrogram_track_length = PublishedTrackLength::default();
            let spectrogram_decode_columns_produced = AtomicU64::new(0);
            let ctx = AnalysisContext {
                event_tx: &event_tx,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: &waveform_decode_active_token,
                spectrogram_cmd_tx: &spectrogram_cmd_tx,
                spectrogram_decode_generation: &spectrogram_decode_generation,
                spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
                spectrogram_track_length: &spectrogram_track_length,
            };

            state.handle_command(AnalysisCommand::SetSpectrogramActive(false), &ctx);
            assert!(matches!(
                spectrogram_cmd_rx.try_recv().unwrap(),
                SpectrogramWorkerCommand::StopSession
            ));
            assert_eq!(spectrogram_decode_generation.load(Ordering::Relaxed), 1);
            state.handle_command(AnalysisCommand::SetSpectrogramActive(false), &ctx);
            state.update_spectrogram_position(200.0, &ctx);
            state.handle_track_change(path.clone(), false, true, 9, &ctx);
            assert_eq!(state.last_spectrogram_position, 0.0);
            state.handle_prepare_gapless_continuation(path.clone(), &ctx);
            state.seek_spectrogram_position(0.5, &ctx);
            state.handle_command(AnalysisCommand::SetFftSize(512), &ctx);
            state.update_spectrogram_position(0.75, &ctx);
            assert!(spectrogram_cmd_rx.try_recv().is_err());
            assert_eq!(spectrogram_decode_generation.load(Ordering::Relaxed), 1);
            assert!(state.staged_continuation_path.is_none());
            assert!(state.staged_centered_rx.is_none());

            state.handle_command(AnalysisCommand::SetSpectrogramActive(true), &ctx);
            let command = spectrogram_cmd_rx.try_recv().unwrap();
            assert!(
                matches!(command, SpectrogramWorkerCommand::NewTrack {
                path: ref resumed_path, track_token: 9, generation: 2, fft_size: 512,
                start_seconds, target_position_seconds: 0.75,
                emit_initial_reset: true, clear_history_on_reset: true, ..
            } if resumed_path == &path && start_seconds < 0.75),
                "{command:?}"
            );
            state.handle_command(AnalysisCommand::SetSpectrogramActive(true), &ctx);
            assert!(spectrogram_cmd_rx.try_recv().is_err());
        }
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn clear_early_continuation_noop_when_no_path() {
        let mut state = AnalysisRuntimeState::new();
        assert!(state.staged_continuation_path.is_none());

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.clear_early_continuation(&ctx);
        // No command should be sent.
        assert!(spectrogram_cmd_rx.try_recv().is_err());
    }

    #[test]
    fn centered_gapless_continues_the_stream_and_finalizes_the_outgoing_track() {
        // Regression for zoom-dependent playhead detachment at track end:
        // at high zoom the file-metadata total_columns_estimate can
        // overshoot the actual playable extent by ~1 second worth of
        // columns.  The outgoing session publishes its decoded extent for
        // its track before the new track's chunks, so Qt can shrink its
        // estimate and detach the centered-mode playhead.  That finalize
        // belongs to the outgoing session's generation, so the switch
        // continues it; the worker emits everything, in order.
        for staged in [false, true] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            channels.generation.store(5, Ordering::Relaxed);
            let mut state = playing_state(SpectrogramDisplayMode::Centered, Path::new("/a.flac"));
            state.active_track_token = 7;
            if staged {
                stage_successor(&mut state, Path::new("/b.flac"));
            }

            state.handle_track_change(PathBuf::from("/b.flac"), false, true, 8, &ctx);

            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            let [SpectrogramWorkerCommand::NewTrack {
                track_token: 8,
                generation: 5,
                emit_initial_reset,
                handoff,
                ..
            }] = commands.as_slice()
            else {
                panic!("expected one NewTrack in generation 5: {commands:?}");
            };
            assert!(handoff.finalize_previous);
            assert_eq!(
                *emit_initial_reset, !staged,
                "staged columns carry the reset"
            );
            assert_eq!(handoff.prelude.len(), usize::from(staged));
            assert!(handoff
                .prelude
                .iter()
                .all(|chunk| chunk.generation == 5 && chunk.track_token == 8));
            assert_eq!(channels.generation.load(Ordering::Relaxed), 5);
            assert!(
                !channels
                    .event_rx
                    .try_iter()
                    .any(|event| matches!(event, AnalysisEvent::PrecomputedSpectrogramChunk(_))),
                "only the worker emits chunks"
            );
        }
    }

    #[test]
    fn centered_gapless_dispatches_new_track_with_reset() {
        // In centered mode, gapless transitions should start a fresh
        // NewTrack session (not ContinueWithFile) with buffer_reset so
        // the UI gets 0-based column indices and a clean ring.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track_a.flac"));
        state.active_track_token = 1;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_track_change(
            PathBuf::from("/tmp/track_b.flac"),
            false, // reset_spectrogram
            true,  // gapless
            2,     // track_token
            &ctx,
        );

        // Should dispatch NewTrack (not ContinueWithFile) because
        // centered mode needs 0-based column indices.
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(
                cmd,
                SpectrogramWorkerCommand::NewTrack {
                    emit_initial_reset: true,
                    clear_history_on_reset: true,
                    ..
                }
            ),
            "centered gapless should dispatch NewTrack with reset, got {cmd:?}"
        );

        // Position offset should be reset for fresh coordinate space.
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn centered_seek_within_window_is_left_to_the_session() {
        // Seeking within the session's window does not restart it: the
        // session keeps its columns if they cover the view, and seeks to
        // the view otherwise.  A position would never seek forward to it.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();
        state.spectrogram_session_start = 0.0;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        // Seek to 60s — within the window [0, 100].
        state.seek_spectrogram_position(60.0, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { position_seconds } if position_seconds == 60.0),
            "centered seek within window should go to the session, got {cmd:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn centered_seek_restarts_when_visible_left_falls_before_retained_ring() {
        // Regression: at max zoom the centered UI ring only retains the
        // latest ~3 screens + lookahead. After enough forward decode,
        // small backward seeks can still fit the original session window
        // while their visible left edge has already been evicted.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.active_session_effective_rate = 44_100;
        state.zoom_level = 16.0;
        state.spectrogram_widget_width = 1_183;
        state.spectrogram_session_widget_width = 1_183;
        state.spectrogram_session_start = 0.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(15_000);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        let seek_target = 3.554;
        let expected_start =
            (seek_target - (state.centered_margin_seconds() - 2.0) * 0.5 - 2.0).max(0.0);
        state.seek_spectrogram_position(seek_target, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::NewTrack {
                start_seconds,
                target_position_seconds,
                clear_history_on_reset,
                ..
            } if (start_seconds - expected_start).abs() < 0.01
                && (target_position_seconds - seek_target).abs() < 0.01
                && !clear_history_on_reset),
            "seek whose visible left edge was evicted from the centered ring should restart, got {cmd:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn centered_seek_outside_window_restarts_near_visible_left_edge() {
        // Restarting from the full conservative margin makes the current
        // viewport wait for thousands of off-screen columns after a seek.
        // Start near the normal centered visible-left edge so the fresh
        // viewport fills first.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.active_session_effective_rate = 48_000;
        state.fft_size = 2_048;
        state.zoom_level = 16.0;
        state.spectrogram_widget_width = 3_440;
        state.spectrogram_session_widget_width = 3_440;
        state.spectrogram_session_start = 0.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        let seek_target = 85.0;
        let full_margin_start = (seek_target - state.centered_margin_seconds()).max(0.0);
        let fast_start =
            (seek_target - (state.centered_margin_seconds() - 2.0) * 0.5 - 2.0).max(0.0);
        assert!(
            fast_start > full_margin_start + 1.0,
            "test setup should distinguish fast viewport start from the old full-margin start"
        );

        state.seek_spectrogram_position(seek_target, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::NewTrack {
                start_seconds,
                target_position_seconds,
                clear_history_on_reset,
                ..
            } if (start_seconds - fast_start).abs() < 0.01
                && (target_position_seconds - seek_target).abs() < 0.01
                && !clear_history_on_reset),
            "centered restart should prioritize the visible-left edge while targeting the playhead, got {cmd:?}"
        );
    }

    #[test]
    fn centered_seek_after_fast_restart_reuses_replenishing_window() {
        // After a fast restart begins near the visible-left edge, small
        // follow-up seeks should reuse the replenishing decoded window
        // instead of requiring the old full-margin window to be present.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();
        state.active_session_effective_rate = 48_000;
        state.fft_size = 2_048;
        state.zoom_level = 1.0;
        state.spectrogram_widget_width = 1_920;
        state.spectrogram_session_widget_width = 1_920;

        let (event_tx, event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        // Placeholder produced count for the restart computation below;
        // shadowed by the real post-restart value before the seek.
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        let first_restart_target = 96.975;
        state.spectrogram_session_start =
            state.spectrogram_restart_start_seconds(first_restart_target, &ctx);
        state.spectrogram_session_margin = state.centered_margin_seconds();

        let produced_after_restart = f64_to_u64_saturating(
            (state.spectrogram_session_start + 35.0)
                * state.current_centered_cols_per_second().unwrap(),
        );
        let spectrogram_decode_columns_produced = AtomicU64::new(produced_after_restart);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        state.seek_spectrogram_position(107.328, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { .. }),
            "small seek after a fast centered restart should go to the running session, got {cmd:?}"
        );
        assert!(
            event_rx.try_recv().is_err(),
            "in-window seek should not emit a synthetic clear reset"
        );
    }

    /// The file at `path`, `seconds` long at `rate`, as a session of it
    /// publishes its length.
    fn published_length(path: &str, seconds: u64, rate: u32) -> PublishedTrackLength {
        let published = PublishedTrackLength::default();
        published.publish(1, Path::new(path), seconds * u64::from(rate), rate);
        published
    }

    /// Shared setup for zoomed-out centered restart tests.  At zoom 0.1
    /// with a 2048 FFT the effective hop is 10240, giving 4.6875 columns
    /// per second and a 1 px-per-column display, so the visible window in
    /// seconds is `width / 4.6875`.
    fn zoomed_out_centered_state(widget_width: u32) -> AnalysisRuntimeState {
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();
        state.active_session_effective_rate = 48_000;
        state.fft_size = 2_048;
        state.zoom_level = 0.1;
        state.spectrogram_widget_width = widget_width;
        state.spectrogram_session_widget_width = widget_width;
        state
    }

    #[test]
    fn centered_restart_locks_to_track_start_when_window_covers_track_near_eof() {
        // Regression for zooming out near the end of a track: when the
        // visible window covers >= 90% of the track the Qt display pins
        // to the full track extent (left edge at column 0).  The decode
        // session must therefore start at the track start, or the left
        // edge of the decoded content shows as permanent black.
        let state = zoomed_out_centered_state(1_300);
        // full_screen = 1300 / 4.6875 = 277.33 s >= 0.9 * 288 s → lock.
        let spectrogram_track_length = published_length("/tmp/track.flac", 288, 48_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, _spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        let start = state.spectrogram_restart_start_seconds(280.0, &ctx);

        assert!(
            start.abs() < 0.01,
            "zoomed-out restart near EOF with a track-covering window must decode from the \
             track start, got {start}"
        );
    }

    #[test]
    fn centered_restart_covers_eof_detached_visible_left_edge() {
        // Below the lock threshold the playhead still detaches from center
        // near EOF: the right edge clamps to the track end and the visible
        // left edge extends to a full window behind it.  The decode window
        // must start at least that far back instead of the centered
        // half-window margin.
        let state = zoomed_out_centered_state(938);
        // full_screen = 938 / 4.6875 = 200.05 s (< 0.9 * 400 s, no lock).
        let spectrogram_track_length = published_length("/tmp/track.flac", 400, 48_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, _spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        // 395 s into a 400 s track: detached (395 > 400 - 200.05/2), so
        // the visible left edge is 400 - 200.05 = 199.95 s.
        let start = state.spectrogram_restart_start_seconds(395.0, &ctx);

        let expected = (400.0_f64 - 938.0 * 10_240.0 / 48_000.0 - 2.0).max(0.0);
        assert!(
            (start - expected).abs() < 0.01,
            "restart near EOF must cover the detached visible left edge ({expected}), got {start}"
        );
        // And it must start earlier than the centered half-window margin,
        // which would leave the detached edge undecoded.
        let centered_start = (395.0 - (state.centered_margin_seconds() - 2.0) * 0.5 - 2.0).max(0.0);
        assert!(
            start < centered_start - 1.0,
            "detached-edge start ({start}) must precede the centered margin start ({centered_start})"
        );
    }

    #[test]
    fn centered_restart_mid_track_keeps_centered_visible_left_start() {
        // Away from EOF the playhead stays centered: the restart start
        // must remain the half-window margin (no extra pre-roll latency).
        let state = zoomed_out_centered_state(938);
        let spectrogram_track_length = published_length("/tmp/track.flac", 400, 48_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, _spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        let start = state.spectrogram_restart_start_seconds(250.0, &ctx);

        // Half the window's 938 columns before the playhead's column, at
        // 4.6875 columns a second, as the view places them.
        let expected = ((250.0 * 4.6875_f64).floor() - 469.0) / 4.6875 - 2.0;
        assert!(
            (start - expected).abs() < 0.01,
            "mid-track restart should keep the centered half-window start ({expected}), got {start}"
        );
    }

    #[test]
    fn centered_restart_without_duration_falls_back_to_centered_left_margin() {
        // Until the worker publishes a track duration (0 ms = unknown),
        // the restart start falls back to the centered half-window margin.
        let state = zoomed_out_centered_state(938);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, _spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        let start = state.spectrogram_restart_start_seconds(395.0, &ctx);

        // Half the window's 938 columns before the playhead's column, at
        // 4.6875 columns a second, as the view places them.
        let expected = ((395.0 * 4.6875_f64).floor() - 469.0) / 4.6875 - 2.0;
        assert!(
            (start - expected).abs() < 0.01,
            "unknown duration should fall back to the centered half-window start ({expected}), \
             got {start}"
        );
    }

    #[test]
    fn centered_seek_near_eof_restarts_when_detached_left_edge_uncovered() {
        // Regression for seeks near the end of a track: the seek-window
        // check must compare against the EOF-detached visible left edge
        // (a full window behind the track end), not the centered
        // half-window margin.  A session whose decoded window starts
        // after that edge must restart even though the centered check
        // would have passed.
        let mut state = zoomed_out_centered_state(610);
        // full_screen = 610 / 4.6875 = 130.13 s; detached left edge at
        // EOF = 288 - 130.13 = 157.87 s.
        let spectrogram_track_length = published_length("/tmp/track.flac", 288, 48_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        // Session started mid-track (e.g. before a widget-width growth)
        // with its decoded window beginning at 200 s.
        state.spectrogram_session_start = 200.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();

        let (event_tx, event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        state.seek_spectrogram_position(287.0, &ctx);

        let expected_start = 288.0 - 610.0 * 10_240.0 / 48_000.0 - 2.0;
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::NewTrack {
                start_seconds,
                target_position_seconds,
                clear_history_on_reset,
                ..
            } if (start_seconds - expected_start).abs() < 0.01
                && (target_position_seconds - 287.0).abs() < 0.01
                && !clear_history_on_reset),
            "seek near EOF with an uncovered detached left edge should restart at the edge, \
             got {cmd:?}"
        );
        // The analysis thread's reset reaches the frontend before the
        // worker opens the file, and ends the old session's columns there.
        assert!(
            matches!(prelude(&cmd), [chunk] if chunk.buffer_reset && chunk.generation == 1),
            "restart path should emit a synthetic buffer reset, got {cmd:?}"
        );
        assert!(event_rx.try_recv().is_err(), "only the worker emits chunks");
    }

    #[test]
    fn centered_seek_near_eof_reuses_window_covering_detached_left_edge() {
        // Conversely, a decoded window that already reaches back past the
        // EOF-detached visible left edge must stay cheap: no restart, no
        // ring clear.
        let mut state = zoomed_out_centered_state(610);
        let spectrogram_track_length = published_length("/tmp/track.flac", 288, 48_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        // Window starting at 100 s covers the detached edge at 157.87 s.
        state.spectrogram_session_start = 100.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();

        let (event_tx, event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_track_length: &spectrogram_track_length,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
        };

        state.seek_spectrogram_position(287.0, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { .. }),
            "seek near EOF whose detached left edge is covered should go to the running session, got {cmd:?}"
        );
        assert!(
            event_rx.try_recv().is_err(),
            "in-window seek should not emit a synthetic clear reset"
        );
    }

    #[test]
    fn centered_seek_uses_session_width_for_zoomed_out_window() {
        // Regression for 6ch AC3 max-zoom-out seeks: the worker session
        // and Qt ring are sized for the width the session started at, but
        // the seek-window check used only the current pane width. On a
        // pane narrowed since, this misclassified an in-window seek as
        // "outside" and restarted decoding from the tail, smearing the
        // display.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.ac3"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();
        state.active_session_effective_rate = 48_000;
        state.zoom_level = 1024.0 / 14_088.0;
        state.spectrogram_widget_width = 1_920;
        state.spectrogram_session_widget_width = 1_920;
        state.spectrogram_session_start = 0.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();
        state.spectrogram_widget_width = 120;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.seek_spectrogram_position(266.791, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { .. }),
            "seek within the session's window should go to the running session, got {cmd:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn centered_seek_uses_playback_rate_when_raw_surround_probe_skips() {
        // Regression for raw surround (AC3/DTS): update_session_compat_params
        // skips the Symphonia probe, so active_session_effective_rate can stay
        // zero even while playback and worker chunks already know the real
        // 48 kHz rate. Falling back to the hard-coded 30 s margin makes
        // whole-track max-zoom-out seeks restart from the tail.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.ac3"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();
        state.snapshot.sample_rate_hz = 48_000;
        state.zoom_level = 1024.0 / 14_088.0;
        state.spectrogram_widget_width = 1_920;
        state.spectrogram_session_widget_width = 1_920;
        state.spectrogram_session_start = 0.0;
        state.spectrogram_session_margin = state.centered_margin_seconds();
        state.spectrogram_widget_width = 1_200;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.seek_spectrogram_position(217.777, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { .. }),
            "seek within the raw-surround window should go to the running session, got {cmd:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn centered_seek_outside_window_restarts_session() {
        // Seeking outside the decoded window should restart the session.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.spectrogram_session_start = 0.0;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        // Seek to 200s — outside the decoded window, so the session
        // should restart near the normal centered visible-left edge.
        let expected_start = (200.0 - (state.centered_margin_seconds() - 2.0) * 0.5 - 2.0).max(0.0);
        state.seek_spectrogram_position(200.0, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::NewTrack {
                start_seconds,
                target_position_seconds,
                clear_history_on_reset,
                ..
            } if (start_seconds - expected_start).abs() < 0.01
                && (target_position_seconds - 200.0).abs() < 0.01
                && !clear_history_on_reset),
            "centered seek outside window should restart, keeping the track's columns, and target the playhead, got {cmd:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn rolling_seek_sends_seek_command() {
        // In rolling mode, seeks must restart the worker session.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        // Its session decodes it.
        state.worker_file = state.active_track_path.clone();

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.seek_spectrogram_position(60.0, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::Seek { .. }),
            "rolling seek should send Seek, got {cmd:?}"
        );
    }

    #[test]
    fn track_change_clears_position_before_settings_restart_in_both_modes() {
        let path = write_engine_test_wave(1, 16_000);
        for mode in [
            SpectrogramDisplayMode::Rolling,
            SpectrogramDisplayMode::Centered,
        ] {
            let mut state = AnalysisRuntimeState::new();
            state.display_mode = mode;
            let (event_tx, _) = unbounded::<AnalysisEvent>();
            let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
            let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
            let waveform_decode_active_token = AtomicU64::new(0);
            let spectrogram_decode_generation = AtomicU64::new(0);
            let spectrogram_track_length = PublishedTrackLength::default();
            let spectrogram_decode_columns_produced = AtomicU64::new(0);
            let ctx = AnalysisContext {
                event_tx: &event_tx,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: &waveform_decode_active_token,
                spectrogram_cmd_tx: &spectrogram_cmd_tx,
                spectrogram_decode_generation: &spectrogram_decode_generation,
                spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
                spectrogram_track_length: &spectrogram_track_length,
            };

            state.active_track_path = Some(path.clone());
            state.active_track_token = 1;
            state.last_spectrogram_position = 120.0;
            state.handle_track_change(path.clone(), true, false, 2, &ctx);
            assert_eq!(state.last_spectrogram_position, 0.0);
            let _ = spectrogram_cmd_rx.try_iter().collect::<Vec<_>>();
            state.handle_command(AnalysisCommand::SetFftSize(512), &ctx);
            let command = spectrogram_cmd_rx.try_recv().unwrap();
            assert!(
                matches!(
                    command,
                    SpectrogramWorkerCommand::NewTrack {
                        track_token: 2,
                        start_seconds: 0.0,
                        target_position_seconds: 0.0,
                        view_anchor: None,
                        ..
                    }
                ),
                "{command:?}"
            );
        }
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn rolling_gapless_dispatches_continue_with_file() {
        // In rolling mode, gapless transitions use ContinueWithFile
        // for seamless scrolling continuity.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/track_a.flac"));
        state.active_track_token = 1;
        state.last_spectrogram_position = 200.0;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        successor_probed(&mut state, "/tmp/track_b.flac");
        state.handle_track_change(
            PathBuf::from("/tmp/track_b.flac"),
            false, // reset_spectrogram
            true,  // gapless
            2,     // track_token
            &ctx,
        );

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::ContinueWithFile { .. }),
            "rolling gapless should dispatch ContinueWithFile, got {cmd:?}"
        );

        // Position offset should accumulate.
        assert!((state.spectrogram_position_offset - 200.0).abs() < 0.01);
        assert_eq!(state.last_spectrogram_position, 0.0);
    }

    #[test]
    fn set_display_mode_command_updates_runtime_and_worker() {
        let mut state = AnalysisRuntimeState::new();
        assert_eq!(state.display_mode, SpectrogramDisplayMode::Rolling);

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &ctx,
        );

        assert_eq!(state.display_mode, SpectrogramDisplayMode::Centered);
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(matches!(
            cmd,
            SpectrogramWorkerCommand::SetDisplayMode(SpectrogramDisplayMode::Centered)
        ));
    }

    #[test]
    fn start_spectrogram_session_uses_file_derived_channel_count() {
        // Verify that start_spectrogram_session uses
        // active_session_channel_count (from the file) rather than
        // the stale spectrogram.pipelines.len() from the previous track.
        let mut state = AnalysisRuntimeState::new();
        // Simulate: previous track was 6-channel, pipelines has 6 entries.
        // New track is stereo → active_session_channel_count should be 2.
        state.active_session_channel_count = 2;
        state.active_track_path = Some(PathBuf::from("/tmp/stereo.flac"));
        state.active_track_token = 1;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.start_spectrogram_session(0.0, true, true, &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        match cmd {
            SpectrogramWorkerCommand::NewTrack { channel_count, .. } => {
                // open_symphonia_file may fail for /tmp/stereo.flac (doesn't exist),
                // which leaves active_session_channel_count at 2.
                // The fallback path uses spectrogram.pipelines.len().max(1) = 1.
                // Either 2 (file-derived) or 1 (fallback) is acceptable; NOT 6.
                assert!(
                    channel_count <= 2,
                    "channel_count should use file-derived count, got {channel_count}"
                );
            }
            _ => panic!("expected NewTrack, got {cmd:?}"),
        }
    }

    #[test]
    fn rolling_gapless_uses_continue_with_file_not_new_track() {
        // Verify rolling mode gapless sends ContinueWithFile (not NewTrack)
        // and accumulates the position offset.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/a.flac"));
        state.active_track_token = 1;
        state.last_spectrogram_position = 200.0;
        state.active_session_channel_count = 2;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        successor_probed(&mut state, "/tmp/b.flac");
        state.handle_track_change(
            PathBuf::from("/tmp/b.flac"),
            false,
            true, // gapless
            2,
            &ctx,
        );

        // Rolling gapless must use ContinueWithFile.
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(cmd, SpectrogramWorkerCommand::ContinueWithFile { .. }),
            "rolling gapless should use ContinueWithFile, got {cmd:?}"
        );
        // Position offset accumulates old track duration.
        assert!((state.spectrogram_position_offset - 200.0).abs() < 0.01);
        assert_eq!(state.last_spectrogram_position, 0.0);
    }

    #[test]
    fn centered_gapless_uses_new_track_with_reset() {
        // Verify centered mode gapless sends NewTrack with reset
        // (not ContinueWithFile) and resets the position offset.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("/tmp/a.flac"));
        state.active_track_token = 1;
        state.last_spectrogram_position = 200.0;
        state.spectrogram_position_offset = 100.0;
        state.active_session_channel_count = 2;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_track_change(
            PathBuf::from("/tmp/b.flac"),
            false,
            true, // gapless
            2,
            &ctx,
        );

        // Centered gapless must use NewTrack with reset.
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(
                cmd,
                SpectrogramWorkerCommand::NewTrack {
                    emit_initial_reset: true,
                    clear_history_on_reset: true,
                    ..
                }
            ),
            "centered gapless should use NewTrack with reset, got {cmd:?}"
        );
        // Position offset is reset for fresh coordinate space.
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn prepare_gapless_is_noop_in_centered_mode() {
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_prepare_gapless_continuation(PathBuf::from("/tmp/next.flac"), &ctx);

        // No commands should be sent (centered mode skips early ContinueWithFile).
        assert!(spectrogram_cmd_rx.try_recv().is_err());
        assert!(state.staged_continuation_path.is_none());
    }

    #[test]
    fn gapless_track_change_with_early_continue_sends_update_token() {
        // When staged_continuation_path matches the incoming path,
        // handle_track_change should send UpdateTrackToken (not ContinueWithFile).
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/a.flac"));
        state.active_track_token = 1;
        state.last_spectrogram_position = 200.0;
        state.staged_continuation_path = Some(PathBuf::from("/tmp/b.flac"));

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_track_change(
            PathBuf::from("/tmp/b.flac"),
            false,
            true, // gapless
            2,
            &ctx,
        );

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(
                cmd,
                SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 }
            ),
            "expected UpdateTrackToken, got {cmd:?}"
        );
        // staged_continuation_path consumed.
        assert!(state.staged_continuation_path.is_none());
        assert!((state.spectrogram_position_offset - 200.0).abs() < 0.01);
        assert_eq!(state.last_spectrogram_position, 0.0);
    }

    #[test]
    fn cancel_staged_continuation_restarts_session() {
        let mut state = AnalysisRuntimeState::new();
        state.staged_continuation_path = Some(PathBuf::from("/tmp/next.flac"));
        state.spectrogram_position_offset = 200.0;
        state.last_spectrogram_position = 50.0;
        state.active_track_path = Some(PathBuf::from("/tmp/current.flac"));

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        let gen_before = spectrogram_decode_generation.load(Ordering::Relaxed);
        state.handle_command(AnalysisCommand::CancelStagedContinuation, &ctx);

        // Path should be cleared.
        assert!(state.staged_continuation_path.is_none());
        // CancelPendingContinue sent to worker.
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(matches!(
            cmd,
            SpectrogramWorkerCommand::CancelPendingContinue
        ));
        // Session restarted — generation incremented.
        let gen_after = spectrogram_decode_generation.load(Ordering::Relaxed);
        assert!(gen_after > gen_before);
        // Position offset reset.
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn clear_staged_continuation_does_not_restart() {
        let mut state = AnalysisRuntimeState::new();
        state.staged_continuation_path = Some(PathBuf::from("/tmp/next.flac"));
        state.spectrogram_position_offset = 200.0;

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        let gen_before = spectrogram_decode_generation.load(Ordering::Relaxed);
        state.handle_command(AnalysisCommand::ClearStagedContinuation, &ctx);

        // Path should be cleared.
        assert!(state.staged_continuation_path.is_none());
        // CancelPendingContinue sent to worker.
        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(matches!(
            cmd,
            SpectrogramWorkerCommand::CancelPendingContinue
        ));
        // Session NOT restarted — generation unchanged.
        let gen_after = spectrogram_decode_generation.load(Ordering::Relaxed);
        assert_eq!(gen_after, gen_before);
        // Position offset preserved.
        assert!((state.spectrogram_position_offset - 200.0).abs() < 0.01);
        assert_eq!(state.last_spectrogram_position, 0.0);
    }

    #[test]
    fn cancel_staged_noop_when_no_path() {
        let mut state = AnalysisRuntimeState::new();
        assert!(state.staged_continuation_path.is_none());

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_command(AnalysisCommand::CancelStagedContinuation, &ctx);

        // No commands should be sent when no early continuation active.
        assert!(spectrogram_cmd_rx.try_recv().is_err());
    }

    #[cfg(feature = "gst")]
    #[test]
    fn prepare_gapless_surround_sends_optimistic_continue() {
        // When the active track and candidate are both .dts files,
        // the surround-optimistic path sends ContinueWithFile without
        // needing to open the file via Symphonia.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/current.dts"));
        state.active_track_token = 7;

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_prepare_gapless_continuation(PathBuf::from("/tmp/next.dts"), &ctx);

        let cmd = spectrogram_cmd_rx.try_recv().unwrap();
        assert!(
            matches!(
                cmd,
                SpectrogramWorkerCommand::ContinueWithFile {
                    ref path,
                    track_token: 7,
                } if path == &PathBuf::from("/tmp/next.dts")
            ),
            "expected ContinueWithFile for /tmp/next.dts with token 7, got {cmd:?}"
        );
        assert_eq!(
            state.staged_continuation_path,
            Some(PathBuf::from("/tmp/next.dts"))
        );
    }

    #[cfg(feature = "gst")]
    #[test]
    fn prepare_gapless_surround_rejects_mixed_extensions() {
        // AC3 active + DTS candidate: surround_optimistic is false,
        // falls through to open_symphonia_file which fails for the
        // nonexistent file, so no ContinueWithFile is sent.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.active_track_path = Some(PathBuf::from("/tmp/current.ac3"));

        let (event_tx, _) = unbounded::<AnalysisEvent>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let (waveform_job_tx, _) = unbounded::<WaveformDecodeJob>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_prepare_gapless_continuation(PathBuf::from("/tmp/next.dts"), &ctx);

        // No ContinueWithFile — surround_optimistic is false and
        // open_symphonia_file fails for the nonexistent path.
        assert!(spectrogram_cmd_rx.try_recv().is_err());
        assert!(state.staged_continuation_path.is_none());
    }

    #[test]
    fn cancel_centered_staging_sets_stop_and_clears_state() {
        let stop = Arc::new(AtomicBool::new(false));
        let (_tx, rx) = unbounded::<PrecomputedSpectrogramChunk>();

        let mut state = AnalysisRuntimeState::new();
        state.staged_centered_rx = Some(rx);
        state.staged_centered_stop = Some(Arc::clone(&stop));
        state.staged_centered_path = Some(PathBuf::from("/test/track.flac"));

        state.cancel_centered_staging();

        assert!(state.staged_centered_rx.is_none());
        assert!(state.staged_centered_stop.is_none());
        assert!(state.staged_centered_thread.is_none());
        assert!(state.staged_centered_path.is_none());
        assert!(stop.load(Ordering::Relaxed));
    }

    #[test]
    fn stop_join_drain_captures_all_staged_output() {
        // Simulate a staging thread that produces chunks and flushes on stop.
        let stop = Arc::new(AtomicBool::new(false));
        let (tx, rx) = unbounded::<PrecomputedSpectrogramChunk>();
        let stop_clone = Arc::clone(&stop);

        let handle = std::thread::Builder::new()
            .name("test-staging".to_string())
            .spawn(move || {
                for i in 0..5u32 {
                    let _ = tx.send(PrecomputedSpectrogramChunk {
                        track_token: 0,
                        generation: 0,
                        columns_u8: vec![0u8; 4],
                        bins_per_column: 4,
                        column_count: 1,
                        channel_count: 1,
                        start_column_index: i,
                        total_columns_estimate: 100,
                        sample_rate_hz: 48_000,
                        hop_size: 1024,
                        fft_size: 6,
                        coverage_seconds: 0.0,
                        complete: false,
                        buffer_reset: false,
                        clear_history: false,
                        column_placement: ColumnPlacement::InOrder,
                        widget_width: 0,
                        track_frames: 0,
                        end_column: 0,
                        replaces_token: 0,
                    });
                    std::thread::sleep(Duration::from_millis(1));
                }
                // Wait for stop signal, then produce one more (flush-on-stop).
                while !stop_clone.load(Ordering::Acquire) {
                    std::thread::sleep(Duration::from_millis(1));
                }
                let _ = tx.send(PrecomputedSpectrogramChunk {
                    track_token: 0,
                    generation: 0,
                    columns_u8: vec![0u8; 4],
                    bins_per_column: 4,
                    column_count: 1,
                    channel_count: 1,
                    start_column_index: 5,
                    total_columns_estimate: 100,
                    sample_rate_hz: 48_000,
                    hop_size: 1024,
                    fft_size: 6,
                    coverage_seconds: 0.0,
                    complete: false,
                    buffer_reset: false,
                    clear_history: false,
                    column_placement: ColumnPlacement::InOrder,
                    widget_width: 0,
                    track_frames: 0,
                    end_column: 0,
                    replaces_token: 0,
                });
            })
            .unwrap();

        // Give the thread time to produce initial chunks.
        std::thread::sleep(Duration::from_millis(20));

        // Signal stop, join, then drain — should get all 6 chunks.
        stop.store(true, Ordering::Release);
        let _ = handle.join();
        let chunks: Vec<_> = rx.try_iter().collect();

        assert_eq!(chunks.len(), 6);
        assert_eq!(chunks[5].start_column_index, 5);
    }

    #[test]
    fn staged_chunks_get_token_rewritten_and_first_gets_reset_flags() {
        let (tx, rx) = unbounded::<PrecomputedSpectrogramChunk>();

        for i in 0..3u32 {
            let _ = tx.send(PrecomputedSpectrogramChunk {
                track_token: 0,
                generation: 0,
                columns_u8: vec![0u8; 12],
                bins_per_column: 4,
                column_count: 3,
                channel_count: 1,
                start_column_index: i * 3,
                total_columns_estimate: 1000,
                sample_rate_hz: 48_000,
                hop_size: 1024,
                fft_size: 6,
                coverage_seconds: 0.0,
                complete: false,
                buffer_reset: false,
                clear_history: false,
                column_placement: ColumnPlacement::InOrder,
                widget_width: 0,
                track_frames: 0,
                end_column: 0,
                replaces_token: 0,
            });
        }
        drop(tx);

        let real_token: u64 = 42;
        let mut first = true;
        let mut rewritten: Vec<PrecomputedSpectrogramChunk> = Vec::new();
        for mut chunk in rx.try_iter() {
            chunk.track_token = real_token;
            if first {
                chunk.buffer_reset = true;
                chunk.clear_history = true;
                first = false;
            }
            rewritten.push(chunk);
        }

        assert_eq!(rewritten.len(), 3);
        assert_eq!(rewritten[0].track_token, 42);
        assert!(rewritten[0].buffer_reset);
        assert!(rewritten[0].clear_history);
        assert_eq!(rewritten[0].start_column_index, 0);
        assert_eq!(rewritten[1].track_token, 42);
        assert!(!rewritten[1].buffer_reset);
        assert!(!rewritten[1].clear_history);
        assert_eq!(rewritten[2].track_token, 42);
        assert!(!rewritten[2].buffer_reset);
    }

    #[test]
    fn zoom_requests_within_the_tolerance_keep_the_current_zoom() {
        assert_eq!(accepted_spectrogram_zoom(0.1, 0.100_559), None);
        assert_eq!(accepted_spectrogram_zoom(0.1, 0.100_934), None);
        assert_eq!(accepted_spectrogram_zoom(0.1, 0.101_2), Some(0.101_2));
        // Clamped first, so a request below the floor at the floor is kept.
        assert_eq!(accepted_spectrogram_zoom(0.05, 0.01), None);
        assert_eq!(accepted_spectrogram_zoom(1.0, 40.0), Some(40.0));
        assert_eq!(accepted_spectrogram_zoom(1.0, 100.0), Some(64.0));
    }

    #[test]
    fn spectrogram_column_hop_matches_the_session_hops() {
        for fft in [512, 2048, 8192] {
            for (rate, zoom) in [
                (48_000, 1.0),
                (48_000, 4.0),
                (48_000, 3.815),
                (44_100, 0.5),
                (96_000, 1.0),
                (96_000, 2.5),
                (192_000, 0.1),
                (22_050, 16.0),
            ] {
                assert_eq!(
                    spectrogram_column_hop(rate, zoom),
                    column_hop::column_hops(fft, zoom, rate).effective_hop,
                );
            }
        }
        assert_eq!(spectrogram_column_hop(48_000, 1.0), 1024);
        assert_eq!(spectrogram_column_hop(48_000, 3.815), 268);
        assert_eq!(spectrogram_column_hop(96_000, 1.0), 2048);
        assert_eq!(spectrogram_column_hop(44_100, 0.1), 10240);
        // The backend's clamp applies.
        assert_eq!(spectrogram_column_hop(48_000, 256.0), 16);
        assert_eq!(spectrogram_column_hop(48_000, 0.001), 20480);
    }

    #[test]
    fn fullscreen_after_centered_seek_refills_newly_exposed_history() {
        for (target, duration_seconds, zoom, fullscreen_width) in [
            (120.0, 300, 1.0, 3_840),
            (290.0, 300, 1.0, 3_840), // EOF detaches the playhead from center.
            (120.0, 300, 16.0, 8_192),
        ] {
            let mut state = AnalysisRuntimeState::new();
            state.display_mode = SpectrogramDisplayMode::Centered;
            state.active_track_path = Some(PathBuf::from("unused-test-track.flac"));
            state.active_track_token = 1;
            state.active_session_effective_rate = 48_000;
            state.zoom_level = zoom;

            let (event_tx, event_rx) = unbounded::<AnalysisEvent>();
            let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
            let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
            let waveform_decode_active_token = AtomicU64::new(0);
            let spectrogram_decode_generation = AtomicU64::new(0);
            let spectrogram_track_length =
                published_length("unused-test-track.flac", duration_seconds, 48_000);
            let spectrogram_decode_columns_produced = AtomicU64::new(0);
            let ctx = AnalysisContext {
                event_tx: &event_tx,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: &waveform_decode_active_token,
                spectrogram_cmd_tx: &spectrogram_cmd_tx,
                spectrogram_decode_generation: &spectrogram_decode_generation,
                spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
                spectrogram_track_length: &spectrogram_track_length,
            };

            state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(1_200), &ctx);
            state.seek_spectrogram_position(target, &ctx);
            assert!(matches!(
                spectrogram_cmd_rx.try_recv().unwrap(),
                SpectrogramWorkerCommand::NewTrack { .. }
            ));
            let narrow_start = state.spectrogram_session_start;
            let generation = spectrogram_decode_generation.load(Ordering::Relaxed);
            event_rx.try_iter().for_each(drop);

            state.handle_command(
                AnalysisCommand::SetSpectrogramWidgetWidth(fullscreen_width),
                &ctx,
            );
            let expected_start = state.spectrogram_restart_start_seconds(target, &ctx);
            assert!(expected_start < narrow_start);
            let commands: Vec<_> = spectrogram_cmd_rx.try_iter().collect();
            assert!(
                commands.iter().any(|cmd| matches!(cmd,
                    SpectrogramWorkerCommand::NewTrack {
                        start_seconds, target_position_seconds, widget_width,
                        generation: new_generation, emit_initial_reset: true,
                        clear_history_on_reset: false, ..
                    } if (*start_seconds - expected_start).abs() < 0.001
                        && (*target_position_seconds - target).abs() < 0.001
                        && *widget_width == fullscreen_width && *new_generation > generation
                )),
                "fullscreen must decode the missing left edge: {commands:?}"
            );
            assert!(commands.iter().any(|cmd| matches!(prelude(cmd), [chunk]
                if chunk.buffer_reset && !chunk.clear_history && chunk.column_count == 0
            )));

            // The session keeps decoding for the fullscreen width while the
            // pane shrinks. Reopening at the same zoom must reuse the
            // replenishing window.
            state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(1_200), &ctx);
            state.handle_command(
                AnalysisCommand::SetSpectrogramWidgetWidth(fullscreen_width),
                &ctx,
            );
            state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(zoom), &ctx);
            assert!(spectrogram_cmd_rx.try_recv().is_err());

            // On a later track the session can start at zero yet lose older
            // columns to ring eviction. Compare against the capacity BEFORE
            // growing; sizing it at the new width would hide the missing data.
            state.last_spectrogram_position = 120.0;
            state.active_track_token = 2;
            state.spectrogram_session_start = 0.0;
            state.spectrogram_widget_width = 1_920;
            state.spectrogram_session_widget_width = 1_920;
            let old_capacity = state.centered_ring_capacity_columns().unwrap();
            let oldest_column = if zoom > 1.0 { 88_900 } else { 4_300 };
            spectrogram_decode_columns_produced
                .store(old_capacity + oldest_column, Ordering::Relaxed);
            state.handle_command(
                AnalysisCommand::SetSpectrogramWidgetWidth(fullscreen_width),
                &ctx,
            );
            assert!(
                spectrogram_cmd_rx.try_iter().any(|cmd| matches!(
                    cmd,
                    SpectrogramWorkerCommand::NewTrack { track_token: 2, .. }
                )),
                "fullscreen must also recover evicted history"
            );
        }
    }

    #[test]
    fn a_session_after_the_viewer_closed_decodes_for_the_pane_not_the_viewer() {
        // The fullscreen viewer used to leave a process-wide maximum that
        // sized every later session's lookahead, and the UI's rings with
        // it, for the viewer. The session running while the viewer closes
        // keeps its width; the next one decodes for the pane.
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = SpectrogramDisplayMode::Centered;
        state.active_track_path = Some(PathBuf::from("unused-test-track.flac"));
        state.active_track_token = 1;
        state.active_session_effective_rate = 96_000;
        state.active_session_channel_count = 6;
        state.spectrogram_view_mode = SpectrogramViewMode::PerChannel;
        state.fft_size = 2_048;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = published_length("unused-test-track.flac", 300, 96_000);
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };
        let capacity_for = |width: u32| {
            retention::SpectrogramBufferConfig {
                width,
                sample_rate: 96_000,
                hop: 2_048,
                bins: 1_025,
                channels: 6,
                zoom: 1.0,
                centered: true,
            }
            .limits(retention::lookahead_seconds())
            .capacity
        };
        let new_track_width = |commands: &[SpectrogramWorkerCommand]| {
            commands.iter().find_map(|cmd| match cmd {
                SpectrogramWorkerCommand::NewTrack {
                    widget_width,
                    handoff,
                    ..
                } => {
                    assert!(
                        handoff
                            .prelude
                            .iter()
                            .all(|chunk| chunk.widget_width == *widget_width),
                        "the chunks a session starts with carry its width"
                    );
                    Some(*widget_width)
                }
                _ => None,
            })
        };

        // The main window's pane, and a session for it.
        state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(2_545), &ctx);
        state.seek_spectrogram_position(120.0, &ctx);
        let commands: Vec<_> = spectrogram_cmd_rx.try_iter().collect();
        assert_eq!(new_track_width(&commands), Some(2_545), "{commands:?}");
        assert_eq!(
            state.centered_ring_capacity_columns(),
            Some(capacity_for(2_545))
        );

        // The viewer opens: the running session grows for it.
        state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(3_440), &ctx);
        spectrogram_cmd_rx.try_iter().for_each(drop);
        assert_eq!(state.spectrogram_session_widget_width, 3_440);
        assert_eq!(
            state.centered_ring_capacity_columns(),
            Some(capacity_for(3_440))
        );

        // It closes: the session decodes on for the viewer's width, which
        // the UI's ring keeps holding until the session ends.
        state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(2_545), &ctx);
        assert!(spectrogram_cmd_rx.try_recv().is_err());
        assert_eq!(state.spectrogram_session_widget_width, 3_440);

        // The next session, here a seek out of the window, is for the pane.
        state.seek_spectrogram_position(250.0, &ctx);
        let commands: Vec<_> = spectrogram_cmd_rx.try_iter().collect();
        assert_eq!(new_track_width(&commands), Some(2_545), "{commands:?}");
        assert_eq!(state.spectrogram_session_widget_width, 2_545);
        assert_eq!(
            state.centered_ring_capacity_columns(),
            Some(capacity_for(2_545))
        );
        // The columns per pane of the 2545 and 3440 pixel views of a 24/96
        // 5.1 track at FFT 2048: a view and the lookahead, 10 s at the pace
        // of 48 kHz (8,572 and 11,257 when 96 kHz columns were 1024 frames).
        assert_eq!(capacity_for(2_545), 8_103);
        assert_eq!(capacity_for(3_440), 10_788);
    }

    #[test]
    fn set_widget_width_growth_notifies_worker_to_extend_lookahead() {
        // Regression for the fullscreen-regression-after-unchanged-zoom
        // skip: a widget-width increase (e.g. fullscreen toggle) must
        // propagate to the running decoder so its centered-mode
        // lookahead park threshold grows to fill the larger display.
        // Without this, the decoder stays parked at the old window's
        // lookahead and the right side of the new fullscreen view
        // shows only the slowly-advancing decode edge.
        for mode in [
            SpectrogramDisplayMode::Rolling,
            SpectrogramDisplayMode::Centered,
        ] {
            let mut state = AnalysisRuntimeState::new();
            state.display_mode = mode;
            state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
            state.active_track_token = 1;

            let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
            let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
            let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
            let waveform_decode_active_token = AtomicU64::new(0);
            let spectrogram_decode_generation = AtomicU64::new(0);
            let spectrogram_track_length = PublishedTrackLength::default();
            let spectrogram_decode_columns_produced = AtomicU64::new(0);
            let ctx = AnalysisContext {
                event_tx: &event_tx,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: &waveform_decode_active_token,
                spectrogram_cmd_tx: &spectrogram_cmd_tx,
                spectrogram_decode_generation: &spectrogram_decode_generation,
                spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
                spectrogram_track_length: &spectrogram_track_length,
            };

            // Default starts at 1920; first shrink to 1000 simulates the
            // windowed layout.  No UpdateWidgetWidth should flow because the
            // session's width has not grown.
            state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(1000), &ctx);
            assert_eq!(state.spectrogram_widget_width, 1000);
            assert_eq!(state.spectrogram_session_widget_width, 1920);
            assert!(
                spectrogram_cmd_rx.try_recv().is_err(),
                "shrinking the widget must not refresh the worker's lookahead"
            );

            // Growing past the session's width (fullscreen on a wider
            // display) must dispatch an UpdateWidgetWidth carrying the new
            // value.
            state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(3840), &ctx);
            assert_eq!(state.spectrogram_widget_width, 3840);
            assert_eq!(state.spectrogram_session_widget_width, 3840);
            let cmd = spectrogram_cmd_rx
                .recv_timeout(Duration::from_millis(50))
                .expect("widget-width growth must send a worker command");
            match cmd {
                SpectrogramWorkerCommand::UpdateWidgetWidth { widget_width } => {
                    assert_eq!(widget_width, 3840);
                }
                other => panic!("expected UpdateWidgetWidth, got {other:?}"),
            }

            // Shrinking back does not refresh again (would just waste work).
            state.handle_command(AnalysisCommand::SetSpectrogramWidgetWidth(1200), &ctx);
            assert_eq!(state.spectrogram_widget_width, 1200);
            assert_eq!(state.spectrogram_session_widget_width, 3840);
            assert!(spectrogram_cmd_rx.try_recv().is_err());
        }
    }

    #[test]
    fn set_zoom_level_with_unchanged_value_skips_session_restart() {
        // Regression: fullscreen toggle fires widthSettleTimer which
        // calls SetSpectrogramZoomLevel(currentZoom) with an unchanged
        // zoom.  Restarting the session in that case wipes the ring
        // and flashes the canvas black for ~100 ms while the decoder
        // catches up.  The existing session's data is still valid at
        // the same hop — the restart must be skipped.
        let mut state = AnalysisRuntimeState::new();
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.active_track_token = 1;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        // Default zoom is 1.0 — set the same again.
        state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(1.0), &ctx);

        // No session restart command should have been sent.
        assert!(
            spectrogram_cmd_rx.try_recv().is_err(),
            "unchanged zoom must not restart the spectrogram session"
        );
        assert_eq!(spectrogram_decode_generation.load(Ordering::Relaxed), 0);
    }

    #[test]
    fn set_zoom_level_with_changed_value_restarts_session() {
        // Counterpart to the skip test: verify a real zoom change
        // still triggers the session restart.
        let mut state = AnalysisRuntimeState::new();
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.active_track_token = 1;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(2.0), &ctx);

        // A real zoom change must send a NewTrack to restart decoding
        // at the new hop.
        let cmd = spectrogram_cmd_rx
            .recv_timeout(Duration::from_millis(50))
            .expect("zoom change must send a spectrogram command");
        match cmd {
            SpectrogramWorkerCommand::NewTrack { .. } => {}
            other => panic!("expected NewTrack for real zoom change, got {other:?}"),
        }
        assert!(
            (state.zoom_level - 2.0).abs() < 0.001,
            "zoom_level should have been updated to the new value"
        );
    }

    #[test]
    fn rolling_zoom_restart_clears_gapless_position_offset() {
        // Regression: after a rolling-mode gapless handoff, a later zoom
        // restart must start from the real playback position. Keeping the
        // old gapless offset causes the first post-restart PositionUpdate to
        // look like a huge forward seek, sending the worker near EOF where
        // it stops feeding after a few seconds.
        let mut state = AnalysisRuntimeState::new();
        state.active_track_path = Some(PathBuf::from("/tmp/track.flac"));
        state.active_track_token = 4;
        state.display_mode = SpectrogramDisplayMode::Rolling;
        state.last_spectrogram_position = 7.6;
        state.spectrogram_position_offset = 232.2;

        let (event_tx, _event_rx) = unbounded::<AnalysisEvent>();
        let (waveform_job_tx, _waveform_job_rx) = unbounded::<WaveformDecodeJob>();
        let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded::<SpectrogramWorkerCommand>();
        let waveform_decode_active_token = AtomicU64::new(0);
        let spectrogram_decode_generation = AtomicU64::new(0);
        let spectrogram_track_length = PublishedTrackLength::default();
        let spectrogram_decode_columns_produced = AtomicU64::new(0);
        let ctx = AnalysisContext {
            event_tx: &event_tx,
            waveform_job_tx: &waveform_job_tx,
            waveform_decode_active_token: &waveform_decode_active_token,
            spectrogram_cmd_tx: &spectrogram_cmd_tx,
            spectrogram_decode_generation: &spectrogram_decode_generation,
            spectrogram_decode_columns_produced: &spectrogram_decode_columns_produced,
            spectrogram_track_length: &spectrogram_track_length,
        };

        state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(2.0), &ctx);

        let cmd = spectrogram_cmd_rx
            .recv_timeout(Duration::from_millis(50))
            .expect("zoom change must send a spectrogram command");
        match cmd {
            SpectrogramWorkerCommand::NewTrack { start_seconds, .. } => {
                assert!(
                    (start_seconds - 7.6).abs() < 0.001,
                    "rolling zoom restart should use the live playback position"
                );
            }
            other => panic!("expected NewTrack for zoom restart, got {other:?}"),
        }
        assert_eq!(
            state.spectrogram_position_offset, 0.0,
            "zoom restart should clear stale rolling gapless offset"
        );
    }

    /// Record that the file helper probed the successor at `path` when it
    /// was staged, and found the live session's format.
    fn successor_probed(state: &mut AnalysisRuntimeState, path: &str) {
        state.active_session_effective_rate = 48_000;
        state.active_session_channel_count = 1;
        state.formats.insert(
            PathBuf::from(path),
            TrackFormat::Known {
                sample_rate: 48_000,
                channels: 2,
            },
            None,
        );
    }

    /// The chunks a `NewTrack` has the worker emit before it opens its file.
    fn prelude(cmd: &SpectrogramWorkerCommand) -> &[PrecomputedSpectrogramChunk] {
        match cmd {
            SpectrogramWorkerCommand::NewTrack { handoff, .. } => &handoff.prelude,
            _ => &[],
        }
    }

    /// Channels and counters for driving `AnalysisRuntimeState` directly.
    struct TestChannels {
        event_tx: Sender<AnalysisEvent>,
        event_rx: Receiver<AnalysisEvent>,
        spectrogram_cmd_tx: Sender<SpectrogramWorkerCommand>,
        spectrogram_cmd_rx: Receiver<SpectrogramWorkerCommand>,
        waveform_job_tx: Sender<WaveformDecodeJob>,
        waveform_job_rx: Receiver<WaveformDecodeJob>,
        waveform_decode_active_token: AtomicU64,
        generation: AtomicU64,
        columns_produced: AtomicU64,
        track_length: PublishedTrackLength,
    }

    /// An output whose spectral stream is full.
    struct Backpressured(Sender<AnalysisEvent>);

    impl AnalysisEventOutput for Backpressured {
        fn send(&self, event: AnalysisEvent) -> Result<(), ()> {
            AnalysisEventOutput::send(&self.0, event)
        }

        fn spectral_backpressured(&self) -> bool {
            true
        }
    }

    impl TestChannels {
        fn new() -> Self {
            let (event_tx, event_rx) = unbounded();
            let (spectrogram_cmd_tx, spectrogram_cmd_rx) = unbounded();
            let (waveform_job_tx, waveform_job_rx) = unbounded();
            Self {
                event_tx,
                event_rx,
                spectrogram_cmd_tx,
                spectrogram_cmd_rx,
                waveform_job_tx,
                waveform_job_rx,
                waveform_decode_active_token: AtomicU64::new(0),
                generation: AtomicU64::new(0),
                columns_produced: AtomicU64::new(0),
                track_length: PublishedTrackLength::default(),
            }
        }

        fn ctx(&self) -> AnalysisContext<'_> {
            self.ctx_with_output(&self.event_tx)
        }

        fn ctx_with_output<'a>(
            &'a self,
            output: &'a dyn AnalysisEventOutput,
        ) -> AnalysisContext<'a> {
            AnalysisContext {
                event_tx: output,
                waveform_job_tx: &self.waveform_job_tx,
                waveform_decode_active_token: &self.waveform_decode_active_token,
                spectrogram_cmd_tx: &self.spectrogram_cmd_tx,
                spectrogram_decode_generation: &self.generation,
                spectrogram_decode_columns_produced: &self.columns_produced,
                spectrogram_track_length: &self.track_length,
            }
        }

        /// The files of the sessions sent to the worker since the last call.
        fn opened_paths(&self) -> Vec<PathBuf> {
            self.spectrogram_cmd_rx
                .try_iter()
                .filter_map(|cmd| match cmd {
                    SpectrogramWorkerCommand::NewTrack { path, .. } => Some(path),
                    _ => None,
                })
                .collect()
        }
    }

    /// Analysis of `path` playing as track 1, with its waveform shown.
    fn playing_state(mode: SpectrogramDisplayMode, path: &Path) -> AnalysisRuntimeState {
        let mut state = AnalysisRuntimeState::new();
        state.display_mode = mode;
        state.active_track_path = Some(path.to_path_buf());
        // Its session decodes it.
        state.worker_file = Some(path.to_path_buf());
        state.active_track_token = 1;
        state.active_session_effective_rate = 48_000;
        state.active_session_channel_count = 1;
        state.snapshot.waveform_peaks = vec![0.5; 4];
        state.snapshot.waveform_complete = true;
        state
    }

    #[test]
    fn toggling_the_frequency_cap_restarts_the_session_at_the_playhead() {
        let path = PathBuf::from("/music/96k.flac");
        for mode in MODES {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(mode, &path);
            state.active_session_effective_rate = 96_000;
            state.fft_size = 2_048;
            state.last_spectrogram_position = 4.0;
            // Off already: nothing to restart.
            state.handle_command(AnalysisCommand::SetSpectrogramFrequencyCap(false), &ctx);
            assert!(channels.spectrogram_cmd_rx.try_recv().is_err(), "{mode:?}");
            assert_eq!(channels.generation.load(Ordering::Relaxed), 0);

            for (capped, generation) in [(true, 1), (false, 2)] {
                state.handle_command(AnalysisCommand::SetSpectrogramFrequencyCap(capped), &ctx);
                let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
                assert!(
                    matches!(
                        commands.as_slice(),
                        [SpectrogramWorkerCommand::NewTrack {
                            frequency_cap,
                            generation: session_generation,
                            fft_size: 2_048,
                            target_position_seconds,
                            emit_initial_reset: true,
                            clear_history_on_reset: true,
                            ..
                        }] if *frequency_cap == capped
                            && *session_generation == generation
                            && (*target_position_seconds - 4.0).abs() < 1e-9
                    ),
                    "{mode:?}: {commands:?}"
                );
                // The same value again keeps the session.
                state.handle_command(AnalysisCommand::SetSpectrogramFrequencyCap(capped), &ctx);
                assert!(channels.spectrogram_cmd_rx.try_recv().is_err(), "{mode:?}");
            }
        }
    }

    #[test]
    fn a_capped_centered_ring_counts_the_bins_it_is_sent() {
        let mut state = playing_state(SpectrogramDisplayMode::Centered, Path::new("/a.flac"));
        state.fft_size = 8_192;
        state.active_session_channel_count = 6;
        state.spectrogram_session_widget_width = 1920;
        for rate in [96_000, 192_000] {
            state.active_session_effective_rate = rate;
            state.frequency_cap = false;
            let full = state.centered_ring_capacity_columns().expect("capacity");
            state.frequency_cap = true;
            let capped = state.centered_ring_capacity_columns().expect("capacity");
            let bins = frequency_cap::shown_bins(8_192, rate, true);
            let config = |bins: usize| retention::SpectrogramBufferConfig {
                width: 1920,
                sample_rate: rate,
                hop: u32::try_from(column_hop::column_hop(rate, 1.0)).unwrap(),
                bins: u32::try_from(bins).unwrap(),
                channels: 6,
                zoom: 1.0,
                centered: true,
            };
            let lookahead = retention::lookahead_seconds();
            assert_eq!(full, config(4_097).limits(lookahead).capacity);
            assert_eq!(capped, config(bins).limits(lookahead).capacity);
            // The byte budget holds more of the narrower columns.
            assert!(capped > full, "{rate} Hz: {capped} <= {full}");
        }
    }

    fn remap(pairs: &[(&Path, &Path)]) -> AnalysisCommand {
        AnalysisCommand::RemapPaths(Arc::new(
            pairs
                .iter()
                .map(|(old, new)| (old.to_path_buf(), new.to_path_buf()))
                .collect(),
        ))
    }

    const MODES: [SpectrogramDisplayMode; 2] = [
        SpectrogramDisplayMode::Rolling,
        SpectrogramDisplayMode::Centered,
    ];

    #[test]
    fn a_renamed_current_track_keeps_its_analysis_and_restarts_from_its_new_path() {
        let (old, new) = (Path::new("/music/old.flac"), Path::new("/music/new.flac"));
        for mode in MODES {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(mode, old);

            state.handle_command(remap(&[(old, new)]), &ctx);
            // The audio is the same, so nothing restarts or clears.
            assert!(matches!(
                channels.spectrogram_cmd_rx.try_recv(),
                Ok(SpectrogramWorkerCommand::RemapPaths(_))
            ));
            assert!(channels.spectrogram_cmd_rx.try_recv().is_err(), "{mode:?}");
            assert!(channels.event_rx.try_recv().is_err(), "{mode:?}");
            assert_eq!(channels.generation.load(Ordering::Relaxed), 0);
            assert_eq!(state.active_track_token, 1);
            assert_eq!(state.snapshot.waveform_peaks, vec![0.5; 4]);

            // A seek out of the decoded window, a zoom change, and Stop
            // then Play. A rolling seek stays in the open file.
            state.handle_command(AnalysisCommand::SeekPosition(500.0), &ctx);
            state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(2.0), &ctx);
            state.handle_command(
                AnalysisCommand::RestartCurrentTrack {
                    position_seconds: 0.0,
                    clear_history: true,
                },
                &ctx,
            );
            let restarts = if mode == SpectrogramDisplayMode::Centered {
                3
            } else {
                2
            };
            assert_eq!(
                channels.opened_paths(),
                vec![new.to_path_buf(); restarts],
                "{mode:?}"
            );
        }
    }

    #[test]
    fn restarts_decode_a_renamed_current_track_from_its_new_path() {
        for mode in MODES {
            let old = write_engine_test_wave(4, 8_000);
            let new = old.with_extension("renamed.wav");
            let generation = Arc::new(AtomicU64::new(0));
            let (spectral_tx, spectral_rx) = unbounded();
            let (engine, _event_rx) =
                AnalysisEngine::new_with_spectrogram_output(Some(SpectrogramOutputRoute {
                    sender: spectral_tx,
                    generation: Arc::clone(&generation),
                    stops: Arc::default(),
                }));
            let wait_for_columns = |after_generation: u64| {
                let deadline = std::time::Instant::now() + Duration::from_secs(5);
                loop {
                    assert!(
                        std::time::Instant::now() < deadline,
                        "{mode:?}: no columns after generation {after_generation}"
                    );
                    if let Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) =
                        spectral_rx.recv_timeout(Duration::from_millis(20))
                    {
                        if chunk.generation > after_generation && chunk.column_count > 0 {
                            assert_eq!(chunk.track_token, 1);
                            return;
                        }
                    }
                }
            };
            engine.command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
            engine.command(AnalysisCommand::SetTrack {
                path: old.clone(),
                reset_spectrogram: true,
                track_token: 1,
                gapless: false,
            });
            wait_for_columns(0);

            std::fs::rename(&old, &new).unwrap();
            engine.command(remap(&[(&old, &new)]));
            for command in [
                AnalysisCommand::SetSpectrogramZoomLevel(2.0),
                AnalysisCommand::RestartCurrentTrack {
                    position_seconds: 0.0,
                    clear_history: true,
                },
            ] {
                let previous = generation.load(Ordering::Relaxed);
                engine.command(command);
                wait_for_columns(previous);
            }
            drop(engine);
            std::fs::remove_file(new).unwrap();
        }
    }

    fn staged_chunk() -> PrecomputedSpectrogramChunk {
        PrecomputedSpectrogramChunk {
            track_token: 0,
            generation: 0,
            columns_u8: vec![0; 12],
            bins_per_column: 4,
            column_count: 3,
            channel_count: 1,
            start_column_index: 0,
            total_columns_estimate: 100,
            sample_rate_hz: 48_000,
            hop_size: 1024,
            fft_size: 6,
            coverage_seconds: 0.0,
            complete: false,
            buffer_reset: false,
            clear_history: false,
            column_placement: ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        }
    }

    /// Stage `path` as the successor, as `PrepareGaplessContinuation` does
    /// in `state`'s display mode once the file helper found its format.
    fn stage_successor(state: &mut AnalysisRuntimeState, path: &Path) {
        state.formats.insert(
            path.to_path_buf(),
            TrackFormat::Known {
                sample_rate: state.active_session_effective_rate,
                channels: state.active_session_channel_count,
            },
            None,
        );
        if state.display_mode == SpectrogramDisplayMode::Rolling {
            state.staged_continuation_path = Some(path.to_path_buf());
        } else {
            let (tx, rx) = unbounded();
            tx.send(staged_chunk()).unwrap();
            state.staged_centered_rx = Some(rx);
            state.staged_centered_stop = Some(Arc::new(AtomicBool::new(false)));
            state.staged_centered_path = Some(path.to_path_buf());
        }
    }

    /// Check that the gapless switch to track 2 used what was staged, and
    /// return the files of the sessions it started.
    fn assert_successor_continued(
        channels: &TestChannels,
        mode: SpectrogramDisplayMode,
    ) -> Vec<PathBuf> {
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        if mode == SpectrogramDisplayMode::Rolling {
            assert!(
                matches!(
                    commands.as_slice(),
                    [SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 }]
                ),
                "the continuation must not be sent again: {commands:?}"
            );
            return Vec::new();
        }
        let staged: Vec<_> = commands.iter().flat_map(prelude).collect();
        assert!(
            matches!(staged.as_slice(), [chunk] if chunk.track_token == 2 && chunk.buffer_reset),
            "the staged columns must be shown: {staged:?}"
        );
        commands
            .into_iter()
            .filter_map(|cmd| match cmd {
                SpectrogramWorkerCommand::NewTrack {
                    path,
                    emit_initial_reset,
                    ..
                } => {
                    assert!(!emit_initial_reset, "the staged columns were reset");
                    Some(path)
                }
                _ => None,
            })
            .collect()
    }

    #[test]
    fn a_renamed_successor_is_continued_at_its_new_path() {
        let (a, a_new) = (Path::new("/music/a.flac"), Path::new("/music/01 a.flac"));
        let (b, b_new) = (Path::new("/music/b.flac"), Path::new("/music/02 b.flac"));
        for mode in MODES {
            // The next track, and Repeat-One, which plays the same file.
            for (successor, successor_new) in [(b, b_new), (a, a_new)] {
                let channels = TestChannels::new();
                let ctx = channels.ctx();
                let mut state = playing_state(mode, a);
                stage_successor(&mut state, successor);

                state.handle_command(remap(&[(a, a_new), (b, b_new)]), &ctx);
                assert!(matches!(
                    channels.spectrogram_cmd_rx.try_recv(),
                    Ok(SpectrogramWorkerCommand::RemapPaths(_))
                ));
                // The engine reports the switch at the new path.
                state.handle_command(
                    AnalysisCommand::SetTrack {
                        path: successor_new.to_path_buf(),
                        reset_spectrogram: false,
                        track_token: 2,
                        gapless: true,
                    },
                    &ctx,
                );
                let opened = assert_successor_continued(&channels, mode);
                assert!(
                    opened.iter().all(|path| path == successor_new),
                    "{opened:?}"
                );

                state.handle_command(
                    AnalysisCommand::RestartCurrentTrack {
                        position_seconds: 0.0,
                        clear_history: true,
                    },
                    &ctx,
                );
                assert_eq!(channels.opened_paths(), vec![successor_new.to_path_buf()]);
            }
        }

        // Where the worker went on with a rolling successor stays known
        // across a rename: reported before it, or after it for a switch
        // made before it, at the path the worker opened.
        let format = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 1,
        };
        for (successor, successor_new) in [(b, b_new), (a, a_new)] {
            for reported_first in [true, false] {
                let case = format!("{} reported_first={reported_first}", successor.display());
                let channels = TestChannels::new();
                let ctx = channels.ctx();
                let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
                state.last_spectrogram_position = 200.0;
                stage_successor(&mut state, successor);
                let generation = channels.generation.load(Ordering::Relaxed);
                let opened = |path: &Path| SessionReport::Opened {
                    generation,
                    track_token: 1,
                    path: path.to_path_buf(),
                    stamp: None,
                    format,
                    continued_at: Some(200.4),
                };
                let set_track = |path: &Path| AnalysisCommand::SetTrack {
                    path: path.to_path_buf(),
                    reset_spectrogram: false,
                    track_token: 2,
                    gapless: true,
                };
                if reported_first {
                    state.handle_session_report(opened(successor), &ctx);
                    state.handle_command(remap(&[(a, a_new), (b, b_new)]), &ctx);
                    state.handle_command(set_track(successor_new), &ctx);
                } else {
                    // The switch is made before the worker opens the file,
                    // which it does at the new path.
                    state.handle_command(set_track(successor), &ctx);
                    assert!(
                        (state.spectrogram_position_offset - 200.0).abs() < 1e-9,
                        "{case}"
                    );
                    state.handle_command(remap(&[(a, a_new), (b, b_new)]), &ctx);
                    state.handle_session_report(opened(successor_new), &ctx);
                }
                assert!(
                    (state.spectrogram_position_offset - 200.4).abs() < 1e-9,
                    "{case}: {}",
                    state.spectrogram_position_offset
                );
                assert!(state.provisional_continuation.is_none(), "{case}");
                // The worker decodes the playing file, so a seek reaches it.
                channels.spectrogram_cmd_rx.try_iter().for_each(drop);
                state.handle_command(AnalysisCommand::SeekPosition(5.0), &ctx);
                let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek { .. }]),
                    "{case}: {commands:?}"
                );
            }
        }
    }

    #[test]
    fn a_seek_after_a_continuation_the_worker_took_reopens_the_active_track() {
        // Rolling, the worker goes on with B, handed to it early, before
        // playback switches; then playback stops on A, and its stop drops
        // the staged B, which cannot take back a continuation the worker
        // took. The view becomes centered, before the stop or after it,
        // and the stop or a replay of A seeks to its start: the worker
        // still decodes B, so the seek must open A afresh, whether or not
        // the worker has reported B yet.
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let format = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 1,
        };
        for reported in [true, false] {
            for centered_before_the_stop in [true, false] {
                let case =
                    format!("reported={reported} centered_before={centered_before_the_stop}");
                let channels = TestChannels::new();
                let ctx = channels.ctx();
                let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
                state.last_spectrogram_position = 200.0;
                state.formats.insert(b.to_path_buf(), format, None);
                state.handle_command(
                    AnalysisCommand::PrepareGaplessContinuation {
                        path: b.to_path_buf(),
                    },
                    &ctx,
                );
                assert!(
                    channels.spectrogram_cmd_rx.try_iter().any(|cmd| matches!(
                        cmd,
                        SpectrogramWorkerCommand::ContinueWithFile { .. }
                    )),
                    "{case}: the worker was handed B"
                );
                if reported {
                    state.handle_session_report(
                        SessionReport::Opened {
                            generation: channels.generation.load(Ordering::Relaxed),
                            track_token: 1,
                            path: b.to_path_buf(),
                            stamp: None,
                            format,
                            continued_at: Some(200.4),
                        },
                        &ctx,
                    );
                }
                let centered =
                    AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered);
                if centered_before_the_stop {
                    state.handle_command(centered.clone(), &ctx);
                }
                // What GStreamer's stop sends.
                state.handle_command(AnalysisCommand::ClearStagedContinuation, &ctx);
                assert!(state.staged_continuation_path.is_none(), "{case}");
                if !centered_before_the_stop {
                    state.handle_command(centered, &ctx);
                }
                channels.spectrogram_cmd_rx.try_iter().for_each(drop);

                state.handle_command(AnalysisCommand::SeekPosition(0.0), &ctx);
                let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
                assert!(
                    matches!(
                        commands.as_slice(),
                        [SpectrogramWorkerCommand::NewTrack {
                            path,
                            target_position_seconds,
                            clear_history_on_reset: true,
                            ..
                        }] if path == a && target_position_seconds.abs() < 1e-9
                    ),
                    "{case}: {commands:?}"
                );

                // The new session decodes A: a seek reaches it as a seek.
                state.handle_command(AnalysisCommand::SeekPosition(0.04), &ctx);
                let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek { .. }]),
                    "{case}: {commands:?}"
                );
            }
        }
    }

    #[test]
    fn a_seek_after_the_session_ended_starts_a_new_one() {
        // A session that ended, failing to open or read its file, takes no
        // seek: a stop's or replay's seek starts a new session instead.
        // The report of a session since superseded changes nothing.
        let a = Path::new("/music/a.flac");
        let failed = SessionReport::Failed {
            generation: 4,
            track_token: 1,
            path: a.to_path_buf(),
            error: "decoding failed (bad data)".to_string(),
        };
        for (report, current) in [
            (SessionReport::Ended { generation: 4 }, true),
            (failed, true),
            (SessionReport::Ended { generation: 3 }, false),
        ] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(SpectrogramDisplayMode::Centered, a);
            channels.generation.store(4, Ordering::Relaxed);
            let case = format!("{report:?}");
            state.handle_session_report(report, &ctx);
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);

            state.handle_command(AnalysisCommand::SeekPosition(0.0), &ctx);
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            if current {
                assert!(
                    matches!(
                        commands.as_slice(),
                        [SpectrogramWorkerCommand::NewTrack { path, generation: 5, .. }]
                            if path == a
                    ),
                    "{case}: {commands:?}"
                );
            } else {
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek { .. }]),
                    "{case}: {commands:?}"
                );
            }
        }
    }

    #[test]
    fn a_seek_after_the_worker_rejected_a_continuation_stays_with_its_session() {
        // The worker stays with A when it rejects B, so a seek in A after
        // the stop reaches its session.
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
        state.formats.insert(
            b.to_path_buf(),
            TrackFormat::Known {
                sample_rate: 48_000,
                channels: 1,
            },
            None,
        );
        state.handle_command(
            AnalysisCommand::PrepareGaplessContinuation {
                path: b.to_path_buf(),
            },
            &ctx,
        );
        state.handle_session_report(
            SessionReport::ContinuationRejected {
                generation: channels.generation.load(Ordering::Relaxed),
                path: b.to_path_buf(),
                stamp: None,
                format: None,
            },
            &ctx,
        );
        state.handle_command(AnalysisCommand::ClearStagedContinuation, &ctx);
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &ctx,
        );
        channels.spectrogram_cmd_rx.try_iter().for_each(drop);

        state.handle_command(AnalysisCommand::SeekPosition(0.0), &ctx);
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        assert!(
            matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek { .. }]),
            "{commands:?}"
        );
    }

    #[test]
    fn a_centered_seek_before_the_worker_reaches_a_rolling_successor_restarts_the_session() {
        // A rolling switch to B before the worker reached it, after which
        // the view becomes centered: the worker still decodes A, so a seek
        // in B, such as a stop's, must not reach it as a seek.
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
        state.last_spectrogram_position = 200.0;
        stage_successor(&mut state, b);
        state.handle_command(
            AnalysisCommand::SetTrack {
                path: b.to_path_buf(),
                reset_spectrogram: false,
                track_token: 2,
                gapless: true,
            },
            &ctx,
        );
        assert!(state.provisional_continuation.is_some());
        state.handle_command(
            AnalysisCommand::SetSpectrogramDisplayMode(SpectrogramDisplayMode::Centered),
            &ctx,
        );
        channels.spectrogram_cmd_rx.try_iter().for_each(drop);

        state.handle_command(AnalysisCommand::SeekPosition(0.0), &ctx);
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        assert!(
            matches!(
                commands.as_slice(),
                [SpectrogramWorkerCommand::NewTrack {
                    path,
                    target_position_seconds,
                    clear_history_on_reset: true,
                    ..
                }] if path == b && target_position_seconds.abs() < 1e-9
            ),
            "{commands:?}"
        );
        assert!(state.provisional_continuation.is_none());
        assert!(state.spectrogram_position_offset.abs() < 1e-9);
    }

    #[test]
    fn a_swap_keeps_each_file_with_its_own_analysis() {
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        for mode in MODES {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            // The file at A plays, and the file at B is staged after it.
            let mut state = playing_state(mode, a);
            stage_successor(&mut state, b);

            state.handle_command(remap(&[(a, b), (b, a)]), &ctx);
            assert_eq!(state.active_track_path.as_deref(), Some(b));
            // The file helper moves the saved waveforms with their files.
            assert!(matches!(
                state.track_io_requests.try_recv(),
                Ok(TrackIoRequest::RemapPaths(renames)) if renames.len() == 2
            ));
            let _ = channels.spectrogram_cmd_rx.try_recv();

            // The staged file is at A now.
            state.handle_command(
                AnalysisCommand::SetTrack {
                    path: a.to_path_buf(),
                    reset_spectrogram: false,
                    track_token: 2,
                    gapless: true,
                },
                &ctx,
            );
            let opened = assert_successor_continued(&channels, mode);
            assert!(opened.iter().all(|path| path == a), "{mode:?}: {opened:?}");
        }
    }

    #[test]
    fn a_session_that_seeked_itself_moves_the_window_a_seek_may_reuse() {
        let channels = TestChannels::new();
        let mut state = playing_state(SpectrogramDisplayMode::Centered, Path::new("/music/a.ac3"));
        state.active_session_effective_rate = 48_000;
        state.spectrogram_widget_width = 1185;
        state.spectrogram_session_start = 100.0;
        channels.generation.store(4, Ordering::Relaxed);

        // A report of a superseded session changes nothing.
        state.handle_session_report(
            SessionReport::Repositioned {
                generation: 3,
                start_seconds: 300.0,
            },
            &channels.ctx(),
        );
        assert!((state.spectrogram_session_start - 100.0).abs() < f64::EPSILON);

        state.handle_session_report(
            SessionReport::Repositioned {
                generation: 4,
                start_seconds: 300.0,
            },
            &channels.ctx(),
        );
        assert!((state.spectrogram_session_start - 300.0).abs() < f64::EPSILON);

        // The columns the session started with are gone, so a seek back
        // among them restarts it instead of expecting them on screen.
        state.handle_command(AnalysisCommand::SeekPosition(120.0), &channels.ctx());
        assert!(
            channels
                .spectrogram_cmd_rx
                .try_iter()
                .any(|cmd| matches!(cmd, SpectrogramWorkerCommand::NewTrack { .. })),
            "the seek must restart the session"
        );
    }

    /// The columns the UI holds of the last session: its ring, as far as
    /// the chunks tell. A centered session sends the left of its view after
    /// the columns at its playhead. Like the UI, it drops the chunks of a
    /// session older than the newest it has taken.
    #[derive(Default)]
    struct ModelRing {
        /// The spans of columns since the last reset, in order and merged.
        columns: Vec<(u64, u64)>,
        reset_pending: bool,
        /// Whether the session behind the columns reached the end.
        complete: bool,
        /// The newest session's generation.
        generation: u64,
        /// Every reset taken, the ring clears of the immediate refills
        /// included.
        resets: usize,
        /// The generation and first column of every reset a session sent:
        /// its first, and those of its seeks.
        session_resets: Vec<(u64, u64)>,
        /// Every column taken.
        columns_taken: u64,
    }

    impl ModelRing {
        fn take(&mut self, chunk: &PrecomputedSpectrogramChunk) {
            if chunk.generation < self.generation {
                return;
            }
            self.generation = chunk.generation;
            self.resets += usize::from(chunk.buffer_reset);
            self.columns_taken += u64::from(chunk.column_count);
            if chunk.buffer_reset && chunk.bins_per_column > 0 {
                self.session_resets
                    .push((chunk.generation, u64::from(chunk.start_column_index)));
                self.reset_pending = true;
                self.complete = false;
            }
            self.complete |= chunk.complete;
            if chunk.column_count == 0 {
                return;
            }
            if std::mem::take(&mut self.reset_pending) {
                self.columns.clear();
            }
            let start = u64::from(chunk.start_column_index);
            let end = start + u64::from(chunk.column_count);
            self.columns.push((start, end));
            self.columns.sort_unstable();
            let mut merged: Vec<(u64, u64)> = Vec::with_capacity(self.columns.len());
            for &(first, last) in &self.columns {
                match merged.last_mut() {
                    Some(previous) if first <= previous.1 => previous.1 = previous.1.max(last),
                    _ => merged.push((first, last)),
                }
            }
            self.columns = merged;
        }

        /// Whether the columns run from `left` past `right` without a gap.
        fn covers(&self, left: u64, right: u64) -> bool {
            self.columns
                .iter()
                .any(|&(first, last)| first <= left && last > right)
        }

        /// The first column since the last reset.
        fn first(&self) -> Option<u64> {
            self.columns.first().map(|&(first, _)| first)
        }
    }

    /// Wait until `done` holds of the ring fed by `engine`'s output.
    #[track_caller]
    fn fill_ring_until(
        events: &Receiver<AnalysisEvent>,
        ring: &mut ModelRing,
        what: &str,
        mut done: impl FnMut(&ModelRing) -> bool,
    ) {
        let deadline = std::time::Instant::now() + Duration::from_secs(30);
        while !done(ring) {
            let left = deadline.saturating_duration_since(std::time::Instant::now());
            match events.recv_timeout(left) {
                Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => ring.take(&chunk),
                Ok(AnalysisEvent::WorkerFailed(error)) => panic!("{what}: {error}"),
                Ok(AnalysisEvent::Snapshot(_) | AnalysisEvent::FileEndsEarly { .. }) => {}
                Err(error) => panic!("{what}: {error}; columns {:?}", ring.columns),
            }
        }
    }

    #[cfg(feature = "gst")]
    const BURST_VIEW_WIDTH: u32 = 1185;
    #[cfg(feature = "gst")]
    /// Columns a second, at the reference hop and 48 kHz.
    const BURST_COLUMNS_PER_SECOND: f64 = 46.875;
    #[cfg(feature = "gst")]
    /// The seconds of a view of [`BURST_VIEW_WIDTH`] columns.
    const BURST_WINDOW_SECONDS: f64 = 25.28;
    #[cfg(feature = "gst")]
    /// The length of the stream, of 720 repeats of 1.024 s: longer than the
    /// 300 s assumed of a file that does not tell its length.
    const BURST_STREAM_SECONDS: f64 = 737.28;

    #[cfg(feature = "gst")]
    fn burst_column(seconds: f64) -> u64 {
        f64_to_u64_saturating(seconds * BURST_COLUMNS_PER_SECOND)
    }

    /// An engine in `mode` that plays a raw AC3 stream, with its ring.
    #[cfg(feature = "gst")]
    fn engine_on_raw_stream(
        name: &str,
        mode: SpectrogramDisplayMode,
    ) -> (AnalysisEngine, Receiver<AnalysisEvent>, ModelRing, PathBuf) {
        let path = std::env::temp_dir().join(format!(
            "ferrous-seek-burst-{name}-{mode:?}-{}.ac3",
            std::process::id()
        ));
        std::fs::write(&path, crate::raw_audio::TEST_AC3.repeat(720)).expect("write fixture");
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramActive(true));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
        engine.command(AnalysisCommand::SetSpectrogramWidgetWidth(BURST_VIEW_WIDTH));
        engine.command(AnalysisCommand::SetTrack {
            path: path.clone(),
            reset_spectrogram: true,
            track_token: 1,
            gapless: false,
        });
        engine.command(AnalysisCommand::PositionUpdate(0.0));
        let mut ring = ModelRing::default();
        fill_ring_until(&events, &mut ring, "the track did not start", |ring| {
            ring.first().is_some()
        });
        (engine, events, ring, path)
    }

    /// Seek through `targets`, each reported as the engine reports it: a
    /// seek, the position it landed at, and the next heartbeat. Returns the
    /// last one.
    #[cfg(feature = "gst")]
    fn seek_burst(engine: &AnalysisEngine, targets: &[f64]) -> f64 {
        for &target in targets {
            engine.command(AnalysisCommand::SeekPosition(target));
            engine.command(AnalysisCommand::PositionUpdate(target));
            engine.command(AnalysisCommand::PositionUpdate(target + 0.04));
        }
        targets[targets.len() - 1]
    }

    /// A burst of seeks in a raw file, whose parser tells its length only
    /// after some frames, must leave the view around the last target
    /// covered, and the columns following playback.
    #[cfg(feature = "gst")]
    #[test]
    fn a_burst_of_seeks_in_a_raw_file_leaves_the_view_covered_and_following_playback() {
        for (mode, seconds_played) in [
            (SpectrogramDisplayMode::Centered, 120),
            (SpectrogramDisplayMode::Rolling, 15),
        ] {
            let (engine, events, mut ring, path) = engine_on_raw_stream("mid", mode);
            let target = seek_burst(&engine, &[692.3, 21.0, 609.7, 53.9, 544.6, 610.2]);
            let left = match mode {
                SpectrogramDisplayMode::Centered => {
                    burst_column(target - BURST_WINDOW_SECONDS / 2.0)
                }
                SpectrogramDisplayMode::Rolling => burst_column(target),
            };

            let what = format!("{mode:?}: the view at {left} was not covered");
            fill_ring_until(&events, &mut ring, &what, |ring| {
                ring.covers(left, burst_column(target))
            });

            // Playback goes on past what the session decoded at first.
            for second in 1..=seconds_played {
                let position = target + f64::from(second);
                engine.command(AnalysisCommand::PositionUpdate(position));
                let what = format!("{mode:?}: the columns stopped at {position} s");
                fill_ring_until(&events, &mut ring, &what, |ring| {
                    ring.covers(left, burst_column(position))
                });
            }
            drop(engine);
            std::fs::remove_file(&path).expect("remove fixture");
        }
    }

    /// Near the end of the file the view stops following the playhead: it
    /// ends with the track, and the session reaches the end soon after it
    /// starts, so no later column would cover its left edge.
    #[cfg(feature = "gst")]
    #[test]
    fn a_seek_near_the_end_of_a_raw_file_covers_the_view_of_its_end() {
        let (engine, events, mut ring, path) =
            engine_on_raw_stream("end", SpectrogramDisplayMode::Centered);
        let target = seek_burst(&engine, &[60.0, 21.0, BURST_STREAM_SECONDS - 5.0]);
        // The session publishes the end once its right reaches it, and
        // fills the left of the view after that.
        let left = burst_column(BURST_STREAM_SECONDS - BURST_WINDOW_SECONDS);
        let what = "the session did not end with the view of the end covered";
        fill_ring_until(&events, &mut ring, what, |ring| {
            ring.complete
                && ring
                    .first()
                    .is_some_and(|first| first > burst_column(target - 60.0))
                && ring.covers(left, burst_column(target))
        });
        drop(engine);
        std::fs::remove_file(&path).expect("remove fixture");
    }

    #[test]
    fn a_seek_is_applied_while_a_staging_thread_cannot_open_its_file() {
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let channels = TestChannels::new();
        let mut state = playing_state(SpectrogramDisplayMode::Centered, a);
        // Holds the staging thread where it would open the file, as a slow
        // network share or GStreamer would.
        let (release_staging, staging_gate) = crossbeam_channel::bounded::<()>(0);
        state.staging_open_gate = Some(staging_gate);
        successor_probed(&mut state, "/music/b.flac");
        state.handle_command(
            AnalysisCommand::PrepareGaplessContinuation {
                path: b.to_path_buf(),
            },
            &channels.ctx(),
        );
        assert!(state.staged_centered_thread.is_some(), "staging started");

        let (done_tx, done_rx) = crossbeam_channel::bounded(1);
        let state = std::thread::scope(|scope| {
            let handler = scope.spawn(|| {
                let ctx = channels.ctx();
                // Seeking back near the end drops the staged successor, then
                // seeks; a zoom change drops it as well.
                state.handle_command(AnalysisCommand::CancelStagedContinuation, &ctx);
                state.handle_command(AnalysisCommand::SeekPosition(500.0), &ctx);
                state.handle_command(AnalysisCommand::SetSpectrogramZoomLevel(2.0), &ctx);
                let _ = done_tx.send(());
                state
            });
            let handled = done_rx.recv_timeout(Duration::from_secs(10)).is_ok();
            // Let a blocked handler finish, so a failure is reported.
            drop(release_staging);
            let state = handler.join().expect("handler");
            assert!(handled, "the seek waited for the staging thread");
            state
        });
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        assert!(
            commands.iter().any(|cmd| matches!(cmd,
                SpectrogramWorkerCommand::NewTrack { target_position_seconds, .. }
                    if (*target_position_seconds - 500.0).abs() < 0.001)),
            "the seek must restart the session: {commands:?}"
        );
        assert!(state.staged_centered_thread.is_none());

        // The stopped thread is joined at shutdown.
        let mut state = state;
        assert_eq!(state.retired_staging.len(), 1);
        state.handle_command(AnalysisCommand::Shutdown, &channels.ctx());
        assert!(state.retired_staging.is_empty());
    }

    #[test]
    fn a_seek_while_the_spectral_stream_is_full_keeps_history_inside_the_analysed_range() {
        for mode in MODES {
            let channels = TestChannels::new();
            let full = Backpressured(channels.event_tx.clone());
            let ctx = channels.ctx_with_output(&full);
            let mut state = playing_state(mode, Path::new("/music/a.flac"));

            state.handle_command(AnalysisCommand::SeekPosition(5.0), &ctx);
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            if mode == SpectrogramDisplayMode::Rolling {
                // Queued columns were decoded before the seek: a new session
                // drops them, and its reset keeps what is on screen.
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                        start_seconds, generation: 1, emit_initial_reset: true,
                        clear_history_on_reset: false, ..
                    }] if (*start_seconds - 5.0).abs() < 0.001),
                    "{commands:?}"
                );
            } else {
                // The target is inside the session's window: the session
                // takes the seek, and nothing restarts or clears.
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek {
                        position_seconds
                    }] if (*position_seconds - 5.0).abs() < 0.001),
                    "{commands:?}"
                );
                assert_eq!(channels.generation.load(Ordering::Relaxed), 0);

                // Outside the window the session restarts, and the UI keeps
                // the track's columns that its window covers.
                state.handle_command(AnalysisCommand::SeekPosition(500.0), &ctx);
                let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
                assert!(
                    matches!(
                        commands.as_slice(),
                        [SpectrogramWorkerCommand::NewTrack {
                            clear_history_on_reset: false,
                            ..
                        }]
                    ),
                    "{commands:?}"
                );
            }
        }
    }

    /// The request the file helper received, which must be the only one.
    fn only_track_io_request(state: &AnalysisRuntimeState) -> TrackIoRequest {
        let requests: Vec<_> = state.track_io_requests.try_iter().collect();
        let [request] = <[_; 1]>::try_from(requests).expect("one request");
        request
    }

    #[test]
    fn a_new_track_is_read_by_the_file_helper_and_its_saved_waveform_shown() {
        let path = Path::new("/music/a.flac");
        for saved in [false, true] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = AnalysisRuntimeState::new();
            state.handle_track_change(path.to_path_buf(), true, false, 4, &ctx);
            assert!(matches!(
                only_track_io_request(&state),
                TrackIoRequest::LoadTrack {
                    track_token: 4,
                    probed_at: None,
                    ..
                }
            ));
            assert!(channels.waveform_job_rx.try_recv().is_err());
            channels.event_rx.try_iter().for_each(drop);

            let stamp = WaveformSourceStamp {
                size_bytes: 10,
                modified_secs: 1,
                modified_nanos: 0,
                file_id: None,
            };
            let loaded = |track_token| TrackIoReply::TrackLoaded {
                track_token,
                stamp: Some(stamp),
                format: Some(TrackFormat::Known {
                    sample_rate: 44_100,
                    channels: 2,
                }),
                peaks: saved.then(|| vec![0.5; 4]),
            };
            // A reply for a track that is no longer current changes nothing.
            state.handle_track_io_reply(loaded(3), &ctx);
            assert_eq!(state.pending_track_load, Some(4));
            state.handle_track_io_reply(loaded(4), &ctx);
            assert_eq!(state.pending_track_load, None);
            assert_eq!(state.active_session_effective_rate, 44_100);
            if saved {
                // Only for the decode worker to drop what it built for the
                // last track.
                assert!(matches!(
                    channels.waveform_job_rx.try_recv(),
                    Ok(WaveformDecodeJob {
                        track_token: 4,
                        decode: false,
                        ..
                    })
                ));
                assert!(channels.event_rx.try_iter().any(|event| matches!(event,
                    AnalysisEvent::Snapshot(snapshot)
                        if snapshot.waveform_complete && snapshot.waveform_peaks == [0.5; 4])));
            } else {
                assert!(matches!(
                    channels.waveform_job_rx.try_recv(),
                    Ok(WaveformDecodeJob {
                        track_token: 4,
                        decode: true,
                        ..
                    })
                ));
            }

            // Playing it again probes it only if the file has changed.
            state.handle_track_change(path.to_path_buf(), true, false, 5, &ctx);
            assert!(matches!(
                only_track_io_request(&state),
                TrackIoRequest::LoadTrack {
                    track_token: 5,
                    probed_at: Some(probed_at),
                    ..
                } if probed_at == stamp
            ));
        }
    }

    #[test]
    fn an_overview_cut_short_by_an_error_is_shown_partial_and_not_saved() {
        let path = Path::new("/music/a.flac");
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = AnalysisRuntimeState::new();
        state.handle_track_change(path.to_path_buf(), true, false, 4, &ctx);
        state.track_io_requests.try_iter().for_each(drop);
        channels.event_rx.try_iter().for_each(drop);

        // The decode stopped at an error 30 s into the file.
        state.handle_waveform_progress(4, done(vec![0.5; 12], 30.0, false), ctx.event_tx);

        let requests: Vec<_> = state.track_io_requests.try_iter().collect();
        assert!(requests.is_empty(), "saved: {requests:?}");
        assert!(channels.event_rx.try_iter().any(|event| matches!(event,
            AnalysisEvent::Snapshot(snapshot)
                if !snapshot.waveform_complete
                    && (snapshot.waveform_coverage_seconds - 30.0).abs() < f32::EPSILON)));

        // A decode that reaches the end of the file is saved, with what it
        // covered, and the stamp of the file it read.
        state.handle_waveform_progress(4, done(vec![0.25; 12], 180.0, true), ctx.event_tx);
        assert!(matches!(
            only_track_io_request(&state),
            TrackIoRequest::SaveWaveform { path: saved, peaks, coverage_seconds, stamp }
                if saved == path && peaks == [0.25; 12]
                    && (coverage_seconds - 180.0).abs() < f32::EPSILON
                    && stamp == Some(decoded_stamp())
        ));
    }

    /// A `GStreamer` overview whose pipeline fails is shown with the audio
    /// decoded before the failure, the audio still queued included, and is
    /// not saved.
    #[cfg(feature = "gst")]
    #[test]
    fn a_gstreamer_overview_cut_short_by_a_failure_is_shown_partial_and_not_saved() {
        use crate::raw_audio::TEST_DTS;

        let path = crate::paths::test_root().join("analysis-failing-overview.dts");
        std::fs::create_dir_all(path.parent().expect("folder")).expect("folder");
        std::fs::write(&path, TEST_DTS).expect("write fixture");
        // The pipeline fails before the decode reads any of its audio.
        let (updates, decoded) = gst_waveform::overview_failing_after(&path, 5, true);
        std::fs::remove_file(&path).expect("remove fixture");
        let (peaks, coverage, progress) = updates.into_iter().last().expect("a last update");

        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = AnalysisRuntimeState::new();
        state.handle_track_change(path.clone(), true, false, 4, &ctx);
        state.track_io_requests.try_iter().for_each(drop);
        channels.event_rx.try_iter().for_each(drop);
        let update = WaveformUpdate::of(peaks, coverage, progress, Some(decoded_stamp()));
        state.handle_waveform_progress(4, update, ctx.event_tx);

        let requests: Vec<_> = state.track_io_requests.try_iter().collect();
        assert!(requests.is_empty(), "saved: {requests:?}");
        assert!(channels.event_rx.try_iter().any(|event| matches!(event,
            AnalysisEvent::Snapshot(snapshot)
                if !snapshot.waveform_complete
                    && (snapshot.waveform_coverage_seconds - decoded).abs() < 1e-3)));
    }

    /// An overview decode that ends with no audio is the track's whole
    /// overview, empty: the plot stops waiting for it, and it is not saved.
    /// One of a track before is dropped (#776).
    #[test]
    fn an_overview_that_ends_with_no_audio_is_published_whole_and_empty() {
        let path = Path::new("/music/a.flac");
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = AnalysisRuntimeState::new();
        state.handle_track_change(path.to_path_buf(), true, false, 4, &ctx);
        state.track_io_requests.try_iter().for_each(drop);
        channels.event_rx.try_iter().for_each(drop);
        let empty_overviews = |channels: &TestChannels| {
            channels
                .event_rx
                .try_iter()
                .filter(|event| {
                    matches!(event, AnalysisEvent::Snapshot(snapshot)
                        if snapshot.waveform_complete && snapshot.waveform_peaks.is_empty())
                })
                .count()
        };

        // A preview with nothing yet is no overview.
        let mut preview = done(Vec::new(), 0.0, false);
        preview.done = false;
        state.handle_waveform_progress(4, preview, ctx.event_tx);
        assert_eq!(empty_overviews(&channels), 0);

        // The track before's decode, which ended with nothing.
        state.handle_waveform_progress(3, done(Vec::new(), 0.0, false), ctx.event_tx);
        assert_eq!(empty_overviews(&channels), 0);
        assert!(!state.snapshot.waveform_complete);

        state.handle_waveform_progress(4, done(Vec::new(), 0.0, false), ctx.event_tx);
        assert_eq!(empty_overviews(&channels), 1);
        assert!(state.snapshot.waveform_complete);
        assert_eq!(state.snapshot.waveform_coverage_seconds, 0.0);
        assert!(!state.snapshot.waveform_ends_early);
        let requests: Vec<_> = state.track_io_requests.try_iter().collect();
        assert!(requests.is_empty(), "saved: {requests:?}");

        // The next track waits for its own.
        state.handle_track_change(path.to_path_buf(), true, false, 5, &ctx);
        assert!(!state.snapshot.waveform_complete);
    }

    /// The overview decode of a file it cannot read ends with a last
    /// update, of no audio, unless another track superseded it (#776).
    #[test]
    fn an_overview_decode_of_a_file_it_cannot_read_ends_with_a_last_update() {
        let folder = crate::paths::test_root().join("analysis-unreadable-overview");
        let _ = std::fs::remove_dir_all(&folder);
        std::fs::create_dir_all(&folder).expect("folder");
        let garbage = folder.join("noise.flac");
        std::fs::write(&garbage, [0x5a_u8; 4096]).expect("write fixture");
        let missing = folder.join("missing.flac");
        for path in [&garbage, &missing] {
            for superseded in [false, true] {
                let mut updates = Vec::new();
                decode_overview_job(path, &|| superseded, |update| updates.push(update), drop);
                if superseded {
                    assert!(updates.is_empty(), "{path:?}: {updates:?}");
                    continue;
                }
                let [update] = <[_; 1]>::try_from(updates).expect("one update");
                assert!(update.done && !update.complete, "{path:?}: {update:?}");
                assert!(update.peaks.is_empty() && update.ends_early.is_none());
                assert_eq!(update.coverage_seconds, 0.0);
            }
        }
        std::fs::remove_dir_all(&folder).expect("remove fixture");
    }

    fn decoded_stamp() -> WaveformSourceStamp {
        WaveformSourceStamp {
            size_bytes: 10,
            modified_secs: 1,
            modified_nanos: 0,
            file_id: Some(crate::file_identity::FileId::from_numbers(1, 2)),
        }
    }

    /// The last update of a decode of the file of [`decoded_stamp`].
    fn done(peaks: Vec<f32>, coverage_seconds: f32, complete: bool) -> WaveformUpdate {
        WaveformUpdate {
            peaks,
            coverage_seconds,
            complete,
            done: true,
            ends_early: None,
            source: Some(decoded_stamp()),
        }
    }

    /// Two files of the same size and time, `a` and `b`, of decodable audio,
    /// each with `extension`; and the folder they are in.
    fn same_size_and_time(
        name: &str,
        audio: &[u8],
        extension: &str,
    ) -> (PathBuf, PathBuf, PathBuf) {
        let folder = crate::paths::test_root().join(format!("analysis-{name}"));
        let _ = std::fs::remove_dir_all(&folder);
        std::fs::create_dir_all(&folder).expect("folder");
        let (a, b) = (
            folder.join(format!("a.{extension}")),
            folder.join(format!("b.{extension}")),
        );
        let time = std::time::UNIX_EPOCH + Duration::from_secs(1_700_000_000);
        for path in [&a, &b] {
            std::fs::write(path, audio).expect("audio");
            File::options()
                .write(true)
                .open(path)
                .and_then(|file| file.set_modified(time))
                .expect("modification time");
        }
        (a, b, folder)
    }

    fn swap(a: &Path, b: &Path) {
        let aside = a.with_extension("aside");
        std::fs::rename(a, &aside).expect("aside");
        std::fs::rename(b, a).expect("b to a");
        std::fs::rename(&aside, b).expect("a to b");
    }

    /// The stamps the overview decode of `path` reports with its updates,
    /// with the files at `a` and `b` swapped, as by another program: before
    /// the decode starts if `before_start`, and at each of its first
    /// `swaps` checks for a cancel; and whether it completed.
    fn decoded_sources(
        path: &Path,
        b: &Path,
        before_start: bool,
        swaps: usize,
    ) -> (Vec<Option<WaveformSourceStamp>>, bool) {
        let source = Cell::new(None);
        let mut sources = Vec::new();
        let mut complete = false;
        if before_start {
            swap(path, b);
        }
        let mut swaps_left = swaps;
        decode_waveform_peaks_stream(
            path,
            64,
            &source,
            &mut PrefillSlot::default(),
            |_, _, progress| {
                sources.push(source.get());
                complete |= progress == OverviewProgress::Complete;
                true
            },
            || {
                if swaps_left > 0 {
                    swap(path, b);
                    swaps_left -= 1;
                }
                false
            },
        )
        .expect("decode");
        assert_eq!(swaps_left, 0, "the decode checked for a cancel too seldom");
        (sources, complete)
    }

    #[test]
    fn a_waveform_is_saved_with_the_stamp_of_the_file_the_decode_opened() {
        let (a, b, folder) = same_size_and_time(
            "decode-opened",
            include_bytes!("fixtures/seek-tone.mp3"),
            "mp3",
        );
        // The track was loaded when the file first at `a` was there; the
        // decode opens the one swapped in since.
        let loaded = track_io::source_stamp(&a).expect("stamp");
        let (sources, complete) = decoded_sources(&a, &b, true, 0);
        assert!(complete);
        let opened = track_io::source_stamp(&a).expect("stamp");
        assert_ne!(opened, loaded);
        assert!(sources.iter().all(|source| *source == Some(opened)));

        // Swapped once the decode has the file open, it reads on, and tells
        // the stamp of the file it opened.
        let (sources, complete) = decoded_sources(&a, &b, false, 1);
        assert!(complete);
        assert!(sources.iter().all(|source| *source == Some(opened)));
        std::fs::remove_dir_all(folder).expect("cleanup");
    }

    #[cfg(feature = "gst")]
    #[test]
    fn a_waveform_gstreamer_decoded_is_saved_with_the_stamp_of_the_file_its_source_opened() {
        let (a, b, folder) =
            same_size_and_time("decode-gst", include_bytes!("fixtures/raw-tone.dts"), "dts");
        // Swapped before the decode starts, or after it starts and before
        // its source opens the file by its path: the file it opens.
        for (before_start, swaps) in [(true, 0), (false, 1)] {
            let (sources, complete) = decoded_sources(&a, &b, before_start, swaps);
            assert!(complete);
            let opened = track_io::source_stamp(&a);
            assert!(opened.is_some());
            assert!(sources.iter().all(|source| *source == opened));
        }

        // Swapped before the source opens the file, and back while it
        // reads: the file at the path has its stamp again, but the decode
        // read the other file, whose stamp it tells.
        let (sources, complete) = decoded_sources(&a, &b, false, 2);
        assert!(complete);
        let read = track_io::source_stamp(&b);
        assert_ne!(read, track_io::source_stamp(&a));
        assert!(sources.iter().all(|source| *source == read));
        std::fs::remove_dir_all(folder).expect("cleanup");
    }

    /// The stamp the overview decode of `path` with `GStreamer` tells for
    /// its last update, and the seconds it covers.
    #[cfg(feature = "gst")]
    fn gst_overview(path: &Path) -> (Option<WaveformSourceStamp>, f32) {
        let source = Cell::new(None);
        let mut finished = None;
        decode_waveform_peaks_stream_gst(
            path,
            64,
            &source,
            &mut PrefillSlot::default(),
            |_, coverage, progress| {
                if progress == OverviewProgress::Complete {
                    finished = Some((source.get(), coverage));
                }
                true
            },
            || false,
        )
        .expect("decode");
        finished.expect("a complete overview")
    }

    #[cfg(feature = "gst")]
    #[test]
    fn a_gstreamer_decode_trims_the_raw_surround_file_it_reads() {
        use crate::raw_audio::{ripped_surround_bytes_after_junk, TEST_DTS};

        // A ripped file whose audio starts late, and a plain stream of the
        // same size, which holds about twice as much audio.
        let (ripped, _) = ripped_surround_bytes_after_junk(12_000, TEST_DTS);
        let plain: Vec<u8> = TEST_DTS
            .iter()
            .copied()
            .cycle()
            .take(ripped.len())
            .collect();
        let folder = crate::paths::test_root().join("analysis-decode-gst-trim");
        let _ = std::fs::remove_dir_all(&folder);
        std::fs::create_dir_all(&folder).expect("folder");
        let (a, b) = (folder.join("a.dts"), folder.join("b.dts"));
        let time = std::time::UNIX_EPOCH + Duration::from_secs(1_700_000_000);
        for (path, bytes) in [(&a, &ripped), (&b, &plain)] {
            std::fs::write(path, bytes).expect("audio");
            File::options()
                .write(true)
                .open(path)
                .and_then(|file| file.set_modified(time))
                .expect("modification time");
        }
        let (ripped_stamp, ripped_coverage) = gst_overview(&a);
        let (plain_stamp, plain_coverage) = gst_overview(&b);
        assert!(
            plain_coverage > ripped_coverage + 0.3,
            "{plain_coverage} s, {ripped_coverage} s"
        );

        // Swapped once the decode has read the audio range of the file at
        // `a`, before its source starts.
        let (from, to) = (a.clone(), b.clone());
        let mut swapped = false;
        gst_waveform::test_hooks::after_each_source_built(move || {
            if !std::mem::replace(&mut swapped, true) {
                swap(&from, &to);
            }
        });
        let (stamp, coverage) = gst_overview(&a);
        gst_waveform::test_hooks::clear();

        // The overview is that of the file whose stamp it tells.
        let expected = if stamp == ripped_stamp {
            ripped_coverage
        } else {
            assert_eq!(stamp, plain_stamp);
            plain_coverage
        };
        assert!(
            (coverage - expected).abs() < 0.05,
            "covers {coverage} s, the file it tells {expected} s"
        );
        std::fs::remove_dir_all(folder).expect("cleanup");
    }

    /// A file source that fails to read past `limit` bytes, as a file on a
    /// share that goes away does.
    struct FailingSource {
        bytes: std::io::Cursor<Vec<u8>>,
        limit: u64,
    }

    impl std::io::Read for FailingSource {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            let left = self.limit.saturating_sub(self.bytes.position());
            if left == 0 {
                return Err(std::io::Error::other("the share went away"));
            }
            let len = buf.len().min(usize::try_from(left).unwrap_or(usize::MAX));
            self.bytes.read(&mut buf[..len])
        }
    }

    impl std::io::Seek for FailingSource {
        fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
            self.bytes.seek(pos)
        }
    }

    impl MediaSource for FailingSource {
        fn is_seekable(&self) -> bool {
            true
        }

        fn byte_len(&self) -> Option<u64> {
            u64::try_from(self.bytes.get_ref().len()).ok()
        }
    }

    /// The overview updates of a Symphonia decode of `source`.
    fn symphonia_overview(source: Box<dyn MediaSource>) -> Vec<(Vec<f32>, f32, OverviewProgress)> {
        let mut updates = Vec::new();
        let decoded = decode_waveform_peaks_symphonia(
            source,
            1024,
            &mut PrefillSlot::default(),
            &mut |peaks, coverage, progress| {
                updates.push((peaks, coverage, progress));
                true
            },
            &mut || false,
        )
        .expect("overview decode");
        assert!(decoded);
        updates
    }

    #[test]
    fn an_overview_reports_completion_only_when_it_reaches_the_end_of_the_file() {
        let wave = write_engine_test_wave(8, 8_000);
        let bytes = std::fs::read(&wave).expect("read fixture");
        std::fs::remove_file(wave).expect("remove fixture");
        let source = |limit| {
            Box::new(FailingSource {
                bytes: std::io::Cursor::new(bytes.clone()),
                limit,
            })
        };

        let updates = symphonia_overview(source(u64::MAX));
        let (_, coverage, progress) = updates.last().expect("final update");
        assert_eq!(*progress, OverviewProgress::Complete);
        assert!((coverage - 8.0).abs() < 0.01, "covers {coverage} s");

        // A read error half way through.
        let updates = symphonia_overview(source(64 * 1024));
        let (peaks, coverage, progress) = updates.last().expect("final update");
        assert_eq!(*progress, OverviewProgress::Truncated);
        assert!((0.5..6.0).contains(coverage), "covers {coverage} s");
        assert!(!peaks.is_empty());
        assert!(updates
            .iter()
            .all(|(_, _, progress)| *progress != OverviewProgress::Complete));
    }

    #[test]
    fn an_overview_finds_a_file_cut_off_before_the_length_in_its_header() {
        let wave = write_engine_test_wave(8, 8_000);
        let mut bytes = std::fs::read(&wave).expect("read fixture");
        std::fs::remove_file(wave).expect("remove fixture");
        // The header still says 8 s; the data stops after 5 s.
        bytes.truncate(44 + 5 * 8_000 * 2);

        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (peaks, coverage, progress) = updates.last().expect("final update");
        assert_eq!(
            *progress,
            OverviewProgress::EndsEarly(CutOff {
                frames: None,
                end_frame: 5 * 8_000,
                sample_rate_hz: 8_000,
            })
        );
        assert!((coverage - 5.0).abs() < 0.01, "covers {coverage} s");
        assert!(!peaks.is_empty());
        let update = WaveformUpdate::of(peaks.clone(), *coverage, *progress, None);
        assert!(update.done && !update.complete);
        assert!(update
            .ends_early
            .is_some_and(|cut| (cut.seconds() - 5.0).abs() < 1e-6));
    }

    /// Interleaved 16-bit samples of a quiet tone, `frames` frames in
    /// `channels` channels.
    fn tone(frames: usize, channels: usize) -> Vec<i32> {
        (0..frames * channels)
            .map(|i| i32::try_from((i / channels * 37) % 2_001).unwrap() - 1_000)
            .collect()
    }

    #[test]
    fn interior_damage_with_an_intact_end_is_no_cut() {
        // 48 kHz stereo FLAC, ten 4,096-frame blocks; the fourth cannot be
        // decoded, and the ones after it can.
        let frames = 10 * 4_096;
        let bytes = test_flac::flac_bytes(&tone(frames, 2), 48_000, 2, 16, Some(3));
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (_, coverage, progress) = updates.last().expect("final update");
        // The damaged block did not decode: the decoded samples fall a block
        // short.
        let whole = 10.0 * 4_096.0 / 48_000.0;
        assert!(
            (whole - coverage - 4_096.0 / 48_000.0).abs() < 1e-3,
            "covers {coverage} s"
        );
        // The decoded timeline reaches the header's length: the file is not
        // cut off, though 85 ms inside it did not decode.
        assert_eq!(*progress, OverviewProgress::Complete);
    }

    #[test]
    fn a_cut_off_flac_ends_where_its_last_whole_block_ends() {
        // Ten blocks in the header; the last one and a half are cut off.
        let frames = 10 * 4_096;
        let mut bytes = test_flac::flac_bytes(&tone(frames, 2), 48_000, 2, 16, None);
        let block_bytes = (bytes.len() - 42) / 10;
        bytes.truncate(bytes.len() - block_bytes * 3 / 2);
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (_, coverage, progress) = updates.last().expect("final update");
        let OverviewProgress::EndsEarly(cut) = *progress else {
            panic!("{progress:?}");
        };
        assert_eq!(cut.frames, Some("FLAC"));
        assert_eq!(cut.end_frame, 8 * 4_096);
        assert!((cut.seconds() - 8.0 * 4_096.0 / 48_000.0).abs() < 1e-6);
        assert!(*coverage <= cut.seconds() + 1e-6, "covers {coverage} s");
        // With a damaged block before the cut too, the cut is where the
        // timeline ends, not where the decoded samples would reach.
        let mut bytes = test_flac::flac_bytes(&tone(frames, 2), 48_000, 2, 16, Some(3));
        bytes.truncate(bytes.len() - block_bytes * 3 / 2);
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (_, _, progress) = updates.last().expect("final update");
        let OverviewProgress::EndsEarly(cut) = *progress else {
            panic!("{progress:?}");
        };
        assert_eq!(cut.end_frame, 8 * 4_096);
    }

    /// A 44.1 kHz stereo FLAC of nine whole blocks and a last one of
    /// 3,852 frames, and the length of its last frame in bytes.
    fn flac_with_a_short_last_block() -> (Vec<u8>, usize, usize) {
        let frames = 9 * 4_096 + 3_852;
        let bytes = test_flac::flac_bytes(&tone(frames, 2), 44_100, 2, 16, None);
        let whole = test_flac::flac_bytes(&tone(9 * 4_096, 2), 44_100, 2, 16, None);
        let last_frame = bytes.len() - whole.len();
        (bytes, frames, last_frame)
    }

    #[test]
    fn a_flac_with_tags_after_its_last_frame_is_complete() {
        let (audio, frames, _) = flac_with_a_short_last_block();
        #[allow(clippy::cast_precision_loss)] // A few seconds of frames.
        let whole = frames as f32 / 44_100.0;
        // A footer-only APEv2 tag with `TAG` where an ID3v1 tag would
        // start, 128 bytes before the end.
        let mut value = vec![b'x'; 120];
        value[24..27].copy_from_slice(b"TAG");
        for (name, tags) in [
            ("ID3v1", test_flac::id3v1_tag()),
            ("APEv2 footer", test_flac::apev2_tag(false)),
            (
                "APEv2 footer with TAG in it",
                test_flac::apev2_tag_with(false, &value),
            ),
            (
                "APEv2 and ID3v1",
                [test_flac::apev2_tag(true), test_flac::id3v1_tag()].concat(),
            ),
        ] {
            let bytes = [audio.clone(), tags].concat();
            let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
            let (_, coverage, progress) = updates.last().expect("final update");
            assert_eq!(*progress, OverviewProgress::Complete, "{name}");
            assert!(
                (coverage - whole).abs() < 1e-4,
                "{name}: covers {coverage} s"
            );
        }
    }

    #[test]
    fn a_flac_with_tag_in_the_audio_of_its_last_frame_is_complete() {
        // `TAG` 128 bytes before the end, in the samples of the last
        // frame: no ID3v1 tag, and no frame to drop.
        let frames = 9 * 4_096 + 3_852;
        let mut samples = tone(frames, 2);
        test_flac::with_tag_marker_at_the_end(&mut samples);
        let bytes = test_flac::flac_bytes(&samples, 44_100, 2, 16, None);
        assert_eq!(&bytes[bytes.len() - 128..bytes.len() - 125], b"TAG");
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (_, coverage, progress) = updates.last().expect("final update");
        assert_eq!(*progress, OverviewProgress::Complete);
        #[allow(clippy::cast_precision_loss)] // A few seconds of frames.
        let whole = frames as f32 / 44_100.0;
        assert!((coverage - whole).abs() < 1e-4, "covers {coverage} s");
    }

    #[test]
    fn a_cut_off_flac_with_a_tag_after_it_still_ends_early() {
        // The last frame is cut in half, and an ID3v1 tag follows.
        let (mut bytes, _, last_frame) = flac_with_a_short_last_block();
        bytes.truncate(bytes.len() - last_frame / 2);
        bytes.extend(test_flac::id3v1_tag());
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (_, coverage, progress) = updates.last().expect("final update");
        let OverviewProgress::EndsEarly(cut) = *progress else {
            panic!("{progress:?}");
        };
        assert_eq!(cut.frames, Some("FLAC"));
        assert_eq!(cut.end_frame, 9 * 4_096);
        assert!(*coverage <= cut.seconds() + 1e-6, "covers {coverage} s");
    }

    #[test]
    fn a_decode_stopped_by_an_error_is_logged_once() {
        crate::frontend_bridge::test_log::clear();
        let (track_io, _track_io_rx) = unbounded();
        let mut state = AnalysisRuntimeState::with_track_io(track_io);
        let (tx, _rx) = unbounded::<AnalysisEvent>();
        state.active_track_token = 7;
        state.active_track_path = Some(PathBuf::from("/fixture/library/broken.flac"));
        let update = |done: bool, token: u64| {
            (
                token,
                WaveformUpdate {
                    peaks: vec![0.5; 12],
                    coverage_seconds: 61.3,
                    complete: false,
                    done,
                    ends_early: None,
                    source: None,
                },
            )
        };
        // Previews, the end, and a stale decode's end.
        for (token, update) in [
            update(false, 7),
            update(false, 7),
            update(true, 7),
            update(true, 6),
        ] {
            state.handle_waveform_progress(token, update, &tx);
        }
        assert_eq!(
            crate::frontend_bridge::test_log::all(),
            ["[ferrous] [analysis] info: The waveform decode of \"/fixture/library/broken.flac\" \
              stopped at a read error after 61.3 s; the waveform shows the audio before it."]
        );
    }

    #[test]
    fn a_cut_off_file_is_reported_once_with_where_playback_stops() {
        assert_eq!(
            ends_early_message(Path::new("/music/04 - Static.flac"), Some("FLAC"), 242.7),
            "04 - Static.flac ends early. The last FLAC frame is cut off, so playback stops at 4:02."
        );
        assert_eq!(
            ends_early_message(Path::new("/music/long.wav"), None, 3723.0),
            "long.wav ends early. Its audio is cut off, so playback stops at 1:02:03."
        );

        let (track_io, _track_io_rx) = unbounded();
        let mut state = AnalysisRuntimeState::with_track_io(track_io);
        let (tx, rx) = unbounded::<AnalysisEvent>();
        state.active_track_token = 4;
        state.active_track_path = Some(PathBuf::from("/music/04 - Static.flac"));
        let update = WaveformUpdate {
            peaks: vec![0.5; 12],
            coverage_seconds: 242.0,
            complete: false,
            done: true,
            ends_early: Some(CutOff {
                frames: Some("FLAC"),
                end_frame: 242 * 48_000,
                sample_rate_hz: 48_000,
            }),
            source: None,
        };
        state.handle_waveform_progress(4, update, &tx);
        assert!(state.snapshot.waveform_ends_early);
        // The coverage it tells is the cut.
        assert!((state.snapshot.waveform_coverage_seconds - 242.0).abs() < 1e-3);
        assert_eq!(state.snapshot.track_token, 4);
        let events: Vec<_> = rx.try_iter().collect();
        let reports: Vec<_> = events
            .iter()
            .filter_map(|event| match event {
                AnalysisEvent::FileEndsEarly { path, message } => Some((path, message)),
                _ => None,
            })
            .collect();
        assert_eq!(reports.len(), 1, "{events:?}");
        assert_eq!(reports[0].0, Path::new("/music/04 - Static.flac"));
        assert!(events.iter().any(|event| matches!(
            event,
            AnalysisEvent::Snapshot(snapshot) if snapshot.waveform_ends_early
        )));

        // An update of another track tells nothing.
        let stale = WaveformUpdate {
            peaks: vec![0.5; 12],
            coverage_seconds: 10.0,
            complete: false,
            done: true,
            ends_early: Some(CutOff {
                frames: None,
                end_frame: 10,
                sample_rate_hz: 1,
            }),
            source: None,
        };
        state.handle_waveform_progress(3, stale, &tx);
        assert!(rx.try_iter().next().is_none());
    }

    #[test]
    fn an_overview_decode_sends_its_first_preview_without_waiting() {
        let wave = write_engine_test_wave(8, 8_000);
        let bytes = std::fs::read(&wave).expect("read fixture");
        std::fs::remove_file(wave).expect("remove fixture");

        // The decode takes far less than the preview interval.
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let [(first, coverage, progress), .., (_, _, last)] = updates.as_slice() else {
            panic!("{} updates", updates.len());
        };
        assert_eq!(*progress, OverviewProgress::Partial);
        assert_eq!(first.len(), MIN_PREVIEW_PEAKS);
        assert!(*coverage < 0.5, "covers {coverage} s");
        assert_eq!(*last, OverviewProgress::Complete);
    }

    #[test]
    fn the_first_overview_preview_is_shown_at_once_and_not_as_complete() {
        let path = Path::new("/music/a.flac");
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = AnalysisRuntimeState::new();
        state.handle_track_change(path.to_path_buf(), true, false, 4, &ctx);
        state.track_io_requests.try_iter().for_each(drop);
        channels.event_rx.try_iter().for_each(drop);

        let preview = WaveformUpdate {
            peaks: vec![0.5; MIN_PREVIEW_PEAKS],
            coverage_seconds: 0.5,
            complete: false,
            done: false,
            ends_early: None,
            source: Some(decoded_stamp()),
        };
        state.handle_waveform_progress(4, preview, ctx.event_tx);

        assert!(state.track_io_requests.try_iter().next().is_none());
        let snapshots: Vec<_> = channels
            .event_rx
            .try_iter()
            .filter_map(|event| match event {
                AnalysisEvent::Snapshot(snapshot) => Some(snapshot),
                _ => None,
            })
            .collect();
        let [snapshot] = snapshots.as_slice() else {
            panic!("{} snapshots", snapshots.len());
        };
        assert!(!snapshot.waveform_complete);
        assert_eq!(snapshot.waveform_peaks.len(), MIN_PREVIEW_PEAKS);
        assert!((snapshot.waveform_coverage_seconds - 0.5).abs() < f32::EPSILON);
    }

    #[test]
    fn an_mp3_overview_starts_where_playback_does() {
        // A click at 0.2 s of 0.4 s; see `fixtures/README.md`.
        let bytes = include_bytes!("fixtures/gapless-click.mp3").to_vec();
        let updates = symphonia_overview(Box::new(std::io::Cursor::new(bytes)));
        let (peaks, coverage, progress) = updates.last().expect("final update");
        assert_eq!(*progress, OverviewProgress::Complete);
        assert!((coverage - 0.4).abs() < 0.001, "covers {coverage} s");
        let loudest = (0..peaks.len())
            .max_by(|&a, &b| peaks[a].total_cmp(&peaks[b]))
            .expect("peaks");
        // Each peak covers an equal share of the 17,640 frames.
        #[allow(clippy::cast_precision_loss)]
        let frames_per_peak = 17_640.0 / peaks.len() as f64;
        #[allow(clippy::cast_precision_loss)]
        let click = loudest as f64 * frames_per_peak;
        assert!(
            (click - 8_820.0).abs() <= 2.0 * frames_per_peak,
            "the click is near frame {click}"
        );
    }

    #[test]
    fn a_gapless_successor_is_probed_once_off_the_analysis_thread() {
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
        state.last_spectrogram_position = 200.0;

        // A probe answered after its staging was dropped is ignored.
        state.handle_prepare_gapless_continuation(b.to_path_buf(), &ctx);
        let TrackIoRequest::ProbeCandidate { request: stale, .. } = only_track_io_request(&state)
        else {
            panic!("expected a probe");
        };
        state.handle_command(AnalysisCommand::ClearStagedContinuation, &ctx);
        let compatible = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 2,
        };
        state.handle_track_io_reply(
            TrackIoReply::CandidateProbed {
                request: stale,
                stamp: None,
                format: compatible,
            },
            &ctx,
        );
        assert!(state.staged_continuation_path.is_none());

        state.handle_prepare_gapless_continuation(b.to_path_buf(), &ctx);
        let TrackIoRequest::ProbeCandidate { request, .. } = only_track_io_request(&state) else {
            panic!("expected a probe");
        };
        assert!(channels.spectrogram_cmd_rx.try_recv().is_err());
        state.handle_track_io_reply(
            TrackIoReply::CandidateProbed {
                request,
                stamp: Some(WaveformSourceStamp {
                    size_bytes: 10,
                    modified_secs: 1,
                    modified_nanos: 0,
                    file_id: None,
                }),
                format: compatible,
            },
            &ctx,
        );
        assert!(matches!(
            channels.spectrogram_cmd_rx.try_recv(),
            Ok(SpectrogramWorkerCommand::ContinueWithFile { ref path, .. }) if path == b
        ));

        // The switch uses what the probe found.
        state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
        assert!(matches!(
            channels.spectrogram_cmd_rx.try_recv(),
            Ok(SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 })
        ));
        assert!(matches!(
            only_track_io_request(&state),
            TrackIoRequest::LoadTrack {
                probed_at: Some(_),
                ..
            }
        ));
        assert!((state.spectrogram_position_offset - 200.0).abs() < 0.001);
    }

    #[test]
    fn an_unprobed_rolling_successor_starts_a_session_that_keeps_history() {
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, Path::new("/music/a.flac"));
        state.last_spectrogram_position = 200.0;

        // Without its format the switch cannot know that the worker's
        // continuous timeline still fits.
        state.handle_track_change(PathBuf::from("/music/b.flac"), false, true, 2, &ctx);
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        assert!(
            matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                start_seconds, emit_initial_reset: true, clear_history_on_reset: false, ..
            }] if *start_seconds == 0.0),
            "{commands:?}"
        );
        assert_eq!(state.spectrogram_position_offset, 0.0);
    }

    #[test]
    fn a_lost_file_helper_is_reported_and_waveforms_are_still_decoded() {
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = AnalysisRuntimeState::with_track_io(unbounded().0);
        state.handle_track_change(PathBuf::from("/music/a.flac"), true, false, 4, &ctx);
        assert!(matches!(
            channels.waveform_job_rx.try_recv(),
            Ok(WaveformDecodeJob { track_token: 4, .. })
        ));
        state.handle_track_change(PathBuf::from("/music/b.flac"), true, false, 5, &ctx);
        assert!(matches!(
            channels.waveform_job_rx.try_recv(),
            Ok(WaveformDecodeJob { track_token: 5, .. })
        ));
        let failures = channels
            .event_rx
            .try_iter()
            .filter(|event| matches!(event, AnalysisEvent::WorkerFailed(_)))
            .count();
        assert_eq!(failures, 1, "the loss is reported once");

        // A load lost with the helper is decoded too.
        let (track_io, requests) = unbounded();
        let mut state = AnalysisRuntimeState::with_track_io(track_io);
        state.handle_track_change(PathBuf::from("/music/a.flac"), true, false, 6, &ctx);
        drop(requests);
        state.handle_track_io_lost(&ctx);
        assert!(matches!(
            channels.waveform_job_rx.try_recv(),
            Ok(WaveformDecodeJob { track_token: 6, .. })
        ));
    }

    #[test]
    fn repeat_one_stages_the_playing_file_without_probing_it_again() {
        let a = Path::new("/music/a.flac");
        for mode in MODES {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = AnalysisRuntimeState::new();
            state.display_mode = mode;
            // Held, so the centered staging thread never opens the file.
            let (release_staging, staging_gate) = crossbeam_channel::bounded::<()>(0);
            state.staging_open_gate = Some(staging_gate);
            state.handle_track_change(a.to_path_buf(), true, false, 1, &ctx);
            let _ = only_track_io_request(&state);
            state.handle_track_io_reply(
                TrackIoReply::TrackLoaded {
                    track_token: 1,
                    stamp: Some(WaveformSourceStamp {
                        size_bytes: 10,
                        modified_secs: 1,
                        modified_nanos: 0,
                        file_id: None,
                    }),
                    format: Some(TrackFormat::Known {
                        sample_rate: 44_100,
                        channels: 2,
                    }),
                    peaks: Some(vec![0.5; 4]),
                },
                &ctx,
            );
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);
            let generation = channels.generation.load(Ordering::Relaxed);

            // About to finish: the same file follows.
            state.handle_prepare_gapless_continuation(a.to_path_buf(), &ctx);
            assert!(state.track_io_requests.try_recv().is_err(), "{mode:?}");
            if mode == SpectrogramDisplayMode::Rolling {
                assert!(matches!(
                    channels.spectrogram_cmd_rx.try_recv(),
                    Ok(SpectrogramWorkerCommand::ContinueWithFile { track_token: 1, .. })
                ));
            } else {
                assert!(state.staged_centered_thread.is_some());
            }

            state.handle_track_change(a.to_path_buf(), false, true, 2, &ctx);
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            if mode == SpectrogramDisplayMode::Rolling {
                assert!(
                    matches!(
                        commands.as_slice(),
                        [SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 }]
                    ),
                    "{commands:?}"
                );
            } else {
                // Nothing was staged yet: a reset in the same generation,
                // after the outgoing track's extent.
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                        track_token: 2, generation: g, emit_initial_reset: true, handoff, ..
                    }] if *g == generation && handoff.finalize_previous),
                    "{commands:?}"
                );
            }
            assert!(matches!(
                only_track_io_request(&state),
                TrackIoRequest::LoadTrack {
                    track_token: 2,
                    probed_at: Some(_),
                    ..
                }
            ));
            drop(release_staging);
            state.handle_command(AnalysisCommand::Shutdown, &ctx);
            assert!(state.retired_staging.is_empty());
        }
    }

    #[test]
    fn a_rolling_continuation_on_a_format_that_changed_starts_afresh_keeping_history() {
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let probed_at = WaveformSourceStamp {
            size_bytes: 10,
            modified_secs: 1,
            modified_nanos: 0,
            file_id: None,
        };
        let changed = WaveformSourceStamp {
            modified_secs: 2,
            ..probed_at
        };
        let cd = TrackFormat::Known {
            sample_rate: 44_100,
            channels: 2,
        };
        let hi_res = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 2,
        };
        // B was probed at 44.1 kHz, then replaced by a 48 kHz file; with and
        // without the continuation sent early, and when the file still fits.
        for (staged_early, reprobed, restarts) in [
            (false, hi_res, true),
            (true, hi_res, true),
            (false, cd, false),
        ] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
            state.active_session_effective_rate = 44_100;
            state.last_spectrogram_position = 200.0;
            state.formats.insert(b.to_path_buf(), cd, Some(probed_at));
            if staged_early {
                state.handle_prepare_gapless_continuation(b.to_path_buf(), &ctx);
                assert!(state.staged_continuation_path.is_some());
            }
            state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
            assert!((state.spectrogram_position_offset - 200.0).abs() < 0.001);
            assert!(matches!(
                only_track_io_request(&state),
                TrackIoRequest::LoadTrack { probed_at: Some(stamp), .. } if stamp == probed_at
            ));
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);
            // Playback has moved on in B meanwhile.
            state.handle_command(AnalysisCommand::PositionUpdate(0.3), &ctx);
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);

            let stamp = if restarts { changed } else { probed_at };
            state.handle_track_io_reply(
                TrackIoReply::TrackLoaded {
                    track_token: 2,
                    stamp: Some(stamp),
                    format: restarts.then_some(reprobed),
                    peaks: None,
                },
                &ctx,
            );
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            if restarts {
                assert_eq!(state.spectrogram_position_offset, 0.0, "{staged_early}");
                assert_eq!(state.active_session_effective_rate, 48_000);
                assert!(
                    matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                        track_token: 2, start_seconds, emit_initial_reset: true,
                        clear_history_on_reset: false, ..
                    }] if (*start_seconds - 0.3).abs() < 0.001),
                    "staged_early={staged_early}: {commands:?}"
                );
            } else {
                assert!(commands.is_empty(), "{commands:?}");
                assert!((state.spectrogram_position_offset - 200.0).abs() < 0.001);
            }
        }
    }

    /// A tone encoded by `encoder` at `rate` Hz with `channels` channels.
    #[cfg(feature = "gst")]
    pub(super) fn encode_tone(
        extension: &str,
        encoder: &str,
        seconds: u32,
        rate: u32,
        channels: u32,
    ) -> PathBuf {
        use gstreamer as gst;
        use gstreamer::prelude::*;
        static NEXT_FIXTURE: AtomicU64 = AtomicU64::new(0);
        gst::init().expect("gstreamer initialization");
        let path = std::env::temp_dir().join(format!(
            "ferrous-analysis-tone-{}-{}.{extension}",
            std::process::id(),
            NEXT_FIXTURE.fetch_add(1, Ordering::Relaxed)
        ));
        let buffers = (seconds * rate).div_ceil(1024);
        let pipeline = gst::parse::launch(&format!(
            "audiotestsrc num-buffers={buffers} samplesperbuffer=1024 freq=440 ! audioconvert \
             ! audio/x-raw,rate={rate},channels={channels} ! audioconvert ! {encoder} \
             ! filesink location={}",
            path.display()
        ))
        .expect("encoder pipeline");
        pipeline.set_state(gst::State::Playing).expect("encode");
        let message = pipeline.bus().expect("bus").timed_pop_filtered(
            gst::ClockTime::from_seconds(30),
            &[gst::MessageType::Eos, gst::MessageType::Error],
        );
        pipeline.set_state(gst::State::Null).expect("stop encoder");
        assert!(
            matches!(
                message.as_ref().map(|message| message.view()),
                Some(gst::MessageView::Eos(_))
            ),
            "{encoder}: {message:?}"
        );
        path
    }

    /// Events until one is a chunk that `done` accepts, calling `tick`
    /// every 50 ms, as playback publishes its position.
    fn events_until(
        rx: &Receiver<AnalysisEvent>,
        tick: impl Fn(),
        done: impl Fn(&PrecomputedSpectrogramChunk) -> bool,
    ) -> Vec<AnalysisEvent> {
        let deadline = std::time::Instant::now() + Duration::from_secs(30);
        let mut events = Vec::new();
        let mut next_tick = std::time::Instant::now();
        loop {
            let now = std::time::Instant::now();
            assert!(now < deadline, "timed out after:\n{}", summarize(&events));
            if now >= next_tick {
                tick();
                next_tick = now + Duration::from_millis(50);
            }
            let Ok(event) = rx.recv_timeout(next_tick.saturating_duration_since(now)) else {
                continue;
            };
            let finished =
                matches!(&event, AnalysisEvent::PrecomputedSpectrogramChunk(chunk) if done(chunk));
            events.push(event);
            if finished {
                return events;
            }
        }
    }

    /// One file of a gapless pair with different formats.
    #[cfg(feature = "gst")]
    struct Tone {
        rate: u32,
        channels: u32,
        seconds: u32,
    }

    /// Play `first` to its end and switch gaplessly to `second`, whose format
    /// differs, in `mode`, and check that the switch restarts cleanly.
    #[cfg(feature = "gst")]
    fn assert_format_change_restarts_cleanly(
        encoded: (&str, &str),
        view: SpectrogramViewMode,
        mode: SpectrogramDisplayMode,
        (first, second): (Tone, Tone),
    ) {
        let (extension, encoder) = encoded;
        let a = encode_tone(
            extension,
            encoder,
            first.seconds,
            first.rate,
            first.channels,
        );
        let b = encode_tone(
            extension,
            encoder,
            second.seconds,
            second.rate,
            second.channels,
        );
        let case = format!("{extension} {view:?} {mode:?}");
        let (engine, events) = AnalysisEngine::new();
        engine.command(AnalysisCommand::SetSpectrogramViewMode(view));
        engine.command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
        let set_track = |path: &Path, track_token, gapless: bool| AnalysisCommand::SetTrack {
            path: path.to_path_buf(),
            reset_spectrogram: !gapless,
            track_token,
            gapless,
        };
        // Symphonia cannot read WavPack, so its format is known only from
        // playing it, once the file helper's probe has failed.
        let play_at = |position: f64| {
            let engine = &engine;
            move || engine.command(AnalysisCommand::PositionUpdate(position))
        };
        if extension == "wv" {
            engine.command(set_track(&b, 1, false));
            events_until(
                &events,
                || {},
                |chunk| chunk.track_token == 1 && chunk.column_count > 0,
            );
        }
        engine.command(set_track(&a, 2, false));
        // Near its end; the worker decodes it to the end.
        events_until(&events, play_at(f64::from(first.seconds) - 0.5), |chunk| {
            chunk.track_token == 2 && chunk.complete
        });

        // About to finish, then the switch, and playback in the new track.
        engine.command(AnalysisCommand::PrepareGaplessContinuation { path: b.clone() });
        engine.command(set_track(&b, 3, true));
        engine.command(AnalysisCommand::PositionUpdate(0.5));
        let after = events_until(&events, play_at(f64::from(second.seconds) - 0.5), |chunk| {
            chunk.track_token == 3 && chunk.complete
        });
        assert!(
            !after
                .iter()
                .any(|event| matches!(event, AnalysisEvent::WorkerFailed(_))),
            "{case}:\n{}",
            summarize(&after)
        );
        let chunks: Vec<_> = after
            .iter()
            .filter_map(|event| match event {
                AnalysisEvent::PrecomputedSpectrogramChunk(chunk) => Some(chunk),
                _ => None,
            })
            .collect();
        let channels = match view {
            SpectrogramViewMode::Downmix => 1,
            SpectrogramViewMode::PerChannel => u8::try_from(second.channels).unwrap(),
        };
        let is_second_format = |chunk: &PrecomputedSpectrogramChunk| {
            chunk.sample_rate_hz == second.rate && chunk.channel_count == channels
        };
        // The outgoing track's token never labels the new file's columns.
        assert!(
            !chunks.iter().any(|chunk| chunk.track_token != 3
                && chunk.bins_per_column > 0
                && is_second_format(chunk)),
            "{case}:\n{}",
            summarize(&after)
        );
        let new_track: Vec<_> = chunks
            .iter()
            .filter(|chunk| chunk.track_token == 3)
            .collect();
        let reset = new_track[0];
        assert!(
            reset.buffer_reset && reset.bins_per_column > 0 && is_second_format(reset),
            "{case}: the new track starts without its reset:\n{}",
            summarize(&after)
        );
        if mode == SpectrogramDisplayMode::Rolling {
            assert!(
                !reset.clear_history,
                "{case}: the rolling history is cleared"
            );
        }
        for chunk in &new_track {
            // Positions are in the new track's timeline, not the continued
            // one, so no seek lands past its end.
            assert!(
                is_second_format(chunk) && chunk.start_column_index <= reset.total_columns_estimate,
                "{case}:\n{}",
                summarize(&after)
            );
        }
        drop(engine);
        std::fs::remove_file(a).expect("remove fixture");
        std::fs::remove_file(b).expect("remove fixture");
    }

    #[cfg(feature = "gst")]
    #[test]
    fn a_gapless_switch_to_another_sample_rate_restarts_cleanly() {
        for mode in MODES {
            assert_format_change_restarts_cleanly(
                ("wv", "wavpackenc"),
                SpectrogramViewMode::Downmix,
                mode,
                (
                    Tone {
                        rate: 44_100,
                        channels: 1,
                        seconds: 20,
                    },
                    Tone {
                        rate: 96_000,
                        channels: 1,
                        seconds: 3,
                    },
                ),
            );
            assert_format_change_restarts_cleanly(
                ("ac3", "avenc_ac3"),
                SpectrogramViewMode::Downmix,
                mode,
                (
                    Tone {
                        rate: 44_100,
                        channels: 2,
                        seconds: 10,
                    },
                    Tone {
                        rate: 48_000,
                        channels: 2,
                        seconds: 3,
                    },
                ),
            );
        }
    }

    #[cfg(feature = "gst")]
    #[test]
    fn a_gapless_switch_to_another_channel_count_restarts_cleanly() {
        for mode in MODES {
            assert_format_change_restarts_cleanly(
                ("wv", "wavpackenc"),
                SpectrogramViewMode::PerChannel,
                mode,
                (
                    Tone {
                        rate: 44_100,
                        channels: 1,
                        seconds: 20,
                    },
                    Tone {
                        rate: 44_100,
                        channels: 2,
                        seconds: 3,
                    },
                ),
            );
            assert_format_change_restarts_cleanly(
                ("ac3", "avenc_ac3"),
                SpectrogramViewMode::PerChannel,
                mode,
                (
                    Tone {
                        rate: 48_000,
                        channels: 2,
                        seconds: 10,
                    },
                    Tone {
                        rate: 48_000,
                        channels: 6,
                        seconds: 3,
                    },
                ),
            );
        }
    }
    #[test]
    fn a_file_the_spectrogram_cannot_read_is_reported_and_the_next_track_analyses() {
        let broken = write_fixture("broken.flac", b"fLaC but not really audio");
        let good = write_engine_test_wave(1, 16_000);
        // Symphonia cannot read the broken file, so the worker tries
        // GStreamer, whose first initialisation builds its registry.  With
        // a fresh cache, as the test script gives each run, that takes
        // seconds, and it is not what the waits below are for.
        #[cfg(feature = "gst")]
        gstreamer::init().expect("gstreamer initialization");
        for mode in MODES {
            let (engine, events) = AnalysisEngine::new();
            engine.command(AnalysisCommand::SetSpectrogramDisplayMode(mode));
            engine.command(AnalysisCommand::SetTrack {
                path: broken.clone(),
                reset_spectrogram: true,
                track_token: 1,
                gapless: false,
            });
            // The worker clears what the UI shows, as a far seek does.
            events_until(
                &events,
                || {},
                |chunk| chunk.track_token == 1 && chunk.buffer_reset && chunk.bins_per_column == 0,
            );
            let message = loop {
                match events.recv_timeout(Duration::from_secs(10)) {
                    Ok(AnalysisEvent::WorkerFailed(message)) => break message,
                    Ok(AnalysisEvent::PrecomputedSpectrogramChunk(chunk)) => {
                        assert_ne!(chunk.track_token, 1, "{mode:?}: {chunk:?}");
                    }
                    Ok(AnalysisEvent::Snapshot(_) | AnalysisEvent::FileEndsEarly { .. }) => {}
                    Err(error) => panic!("{mode:?}: the failure is not reported: {error}"),
                }
            };
            let name = broken.file_name().unwrap().to_string_lossy().into_owned();
            assert_eq!(
                message,
                format!("The spectrogram cannot show {name}: its audio could not be read."),
                "{mode:?}"
            );

            // The worker is still there for the next track.
            engine.command(AnalysisCommand::SetTrack {
                path: good.clone(),
                reset_spectrogram: true,
                track_token: 2,
                gapless: false,
            });
            let next = events_until(
                &events,
                || {},
                |chunk| chunk.track_token == 2 && chunk.column_count > 0,
            );
            assert!(
                !next
                    .iter()
                    .any(|event| matches!(event, AnalysisEvent::WorkerFailed(_))),
                "{mode:?}:\n{}",
                summarize(&next)
            );
        }
        std::fs::remove_file(broken).expect("remove fixture");
        std::fs::remove_file(good).expect("remove fixture");
    }

    fn opened(
        generation: u64,
        track_token: u64,
        path: &Path,
        format: TrackFormat,
    ) -> SessionReport {
        SessionReport::Opened {
            generation,
            track_token,
            path: path.to_path_buf(),
            stamp: None,
            format,
            continued_at: None,
        }
    }

    #[test]
    fn the_format_the_worker_opened_replaces_a_failed_probe_in_both_modes() {
        let (a, b) = (Path::new("/music/a.wv"), Path::new("/music/b.wv"));
        let hi_res = TrackFormat::Known {
            sample_rate: 96_000,
            channels: 2,
        };
        for mode in MODES {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(mode, a);
            state.active_session_effective_rate = 44_100;
            state.spectrogram_view_mode = SpectrogramViewMode::PerChannel;
            state.active_session_channel_count = 1;
            // The helper could not read B before; the switch cannot know.
            state
                .formats
                .insert(b.to_path_buf(), TrackFormat::Unknown, None);
            state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
            let _ = only_track_io_request(&state);
            let generation = channels.generation.load(Ordering::Relaxed);
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);

            // A report from a session since superseded changes nothing.
            state.handle_session_report(opened(generation + 1, 2, b, hi_res), &ctx);
            assert_eq!(state.active_session_effective_rate, 44_100, "{mode:?}");
            state.handle_session_report(opened(generation, 2, b, hi_res), &ctx);
            assert_eq!(state.active_session_effective_rate, 96_000, "{mode:?}");
            assert_eq!(state.active_session_channel_count, 2, "{mode:?}");
            // The helper's failed probe, answered later, does not undo it.
            state.handle_track_io_reply(
                TrackIoReply::TrackLoaded {
                    track_token: 2,
                    stamp: None,
                    format: Some(TrackFormat::Unknown),
                    peaks: None,
                },
                &ctx,
            );
            assert_eq!(state.active_session_effective_rate, 96_000, "{mode:?}");
            assert_eq!(
                state.formats.get(b).map(|probed| probed.format),
                Some(hi_res)
            );
            let cols_per_second = state.current_centered_cols_per_second().expect("rate");
            // Columns of 96 kHz come at the pace of 48 kHz.
            assert!(
                (cols_per_second - 96_000.0 / 2048.0).abs() < 0.001,
                "{mode:?}"
            );

            // A is judged from what the worker read of B when it follows.
            state.handle_session_report(
                opened(
                    generation,
                    2,
                    a,
                    TrackFormat::Known {
                        sample_rate: 44_100,
                        channels: 1,
                    },
                ),
                &ctx,
            );
            assert_eq!(state.active_session_effective_rate, 96_000, "{mode:?}");
            state.last_spectrogram_position = 100.0;
            state.handle_track_change(a.to_path_buf(), false, true, 3, &ctx);
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            assert!(
                matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                    track_token: 3, start_seconds, emit_initial_reset: true, ..
                }] if *start_seconds == 0.0),
                "{mode:?}: {commands:?}"
            );
            assert_eq!(state.spectrogram_position_offset, 0.0);
        }
    }

    #[test]
    fn a_rolling_continuation_the_worker_rejects_starts_afresh_at_the_playback_position() {
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let surround = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 6,
        };
        let rejected = |generation, path: &Path| SessionReport::ContinuationRejected {
            generation,
            path: path.to_path_buf(),
            stamp: None,
            format: Some(surround),
        };
        // Rejected before the switch, or after it: by a session parked at
        // the outgoing track's end, or by one that ended with it, which the
        // worker reports first.
        for (rejected_first, ended_first) in [(true, false), (false, false), (false, true)] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
            // A's session.
            channels.generation.store(1, Ordering::Relaxed);
            state.spectrogram_view_mode = SpectrogramViewMode::PerChannel;
            state.active_session_channel_count = 2;
            state.last_spectrogram_position = 200.0;
            // B was probed in stereo, and has been replaced by a 5.1 file
            // since: the worker finds that when it opens it.
            state.formats.insert(
                b.to_path_buf(),
                TrackFormat::Known {
                    sample_rate: 48_000,
                    channels: 2,
                },
                None,
            );
            state.handle_prepare_gapless_continuation(b.to_path_buf(), &ctx);
            assert!(matches!(
                channels.spectrogram_cmd_rx.try_recv(),
                Ok(SpectrogramWorkerCommand::ContinueWithFile { .. })
            ));
            let generation = channels.generation.load(Ordering::Relaxed);
            if rejected_first {
                state.handle_session_report(rejected(generation, b), &ctx);
                assert!(state.staged_continuation_path.is_none());
                assert!(channels.spectrogram_cmd_rx.try_recv().is_err());
            }
            state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
            if !rejected_first {
                assert!(matches!(
                    channels.spectrogram_cmd_rx.try_recv(),
                    Ok(SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 })
                ));
                assert!((state.spectrogram_position_offset - 200.0).abs() < 0.001);
                state.handle_command(AnalysisCommand::PositionUpdate(0.4), &ctx);
                channels.spectrogram_cmd_rx.try_iter().for_each(drop);
                if ended_first {
                    state.handle_session_report(SessionReport::Ended { generation }, &ctx);
                }
                state.handle_session_report(rejected(generation, b), &ctx);
            }
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            let start = if rejected_first { 0.0 } else { 0.4 };
            // After a session that ended, the restart continues its
            // generation: the columns it sent up to the outgoing track's
            // end stay. A parked one's are made stale.
            assert!(
                matches!(commands.as_slice(), [SpectrogramWorkerCommand::NewTrack {
                    track_token: 2, start_seconds, emit_initial_reset: true,
                    clear_history_on_reset: false, channel_count: 6, generation: g, ..
                }] if (*start_seconds - start).abs() < 0.001
                    && (*g == generation) == ended_first
                    && *g >= generation),
                "rejected_first={rejected_first} ended_first={ended_first}: {commands:?}"
            );
            assert_eq!(state.worker_file.as_deref(), Some(b));
            assert_eq!(state.spectrogram_position_offset, 0.0);
            state.handle_command(AnalysisCommand::PositionUpdate(0.5), &ctx);
            assert!(matches!(
                channels.spectrogram_cmd_rx.try_recv(),
                Ok(SpectrogramWorkerCommand::PositionUpdate { position_seconds }) if position_seconds == 0.5
            ));
            if !ended_first {
                // A rejection the restart superseded changes nothing.
                state.handle_session_report(rejected(generation, b), &ctx);
                assert!(channels.spectrogram_cmd_rx.try_recv().is_err());
            }
        }
    }

    /// How the worker's rejection of a continuation reaches the analysis
    /// thread: after playback switched to the file, or before; or after the
    /// switch in a view that went centered since.
    #[derive(Debug, Clone, Copy, PartialEq)]
    enum RejectedContinuation {
        AfterTheSwitch,
        BeforeTheSwitch,
        AfterTheSwitchCentered,
    }

    #[test]
    fn a_rejected_continuation_leaves_the_outgoing_track_its_last_column() {
        use RejectedContinuation::{AfterTheSwitch, AfterTheSwitchCentered, BeforeTheSwitch};
        for case in [AfterTheSwitch, BeforeTheSwitch, AfterTheSwitchCentered] {
            // The worker, still decoding A, reaches its end with the
            // continuation to B pending, and finds that B does not fit: its
            // rate differs. It sends A's last column, which the end left
            // for B's rows, then reports the rejection. After the switch,
            // a rolling view starts B afresh at the playback position.
            let a = write_engine_test_wave_frames(2 * 8_000 + 333, 8_000);
            let b = write_engine_test_wave(1, 16_000);
            let generation = Arc::new(AtomicU64::new(0));
            let (spectra, spectra_rx) = unbounded();
            let (snapshots, _snapshot_rx) = unbounded();
            let outputs = AnalysisOutputs {
                snapshots,
                spectra,
                generation: Arc::clone(&generation),
                pending_resets: Arc::default(),
                closed: Arc::default(),
            };
            let (cmd_tx, cmd_rx) = unbounded();
            let (waveform_job_tx, _waveform_jobs) = unbounded();
            let waveform_decode_active_token = AtomicU64::new(0);
            let columns_produced = Arc::new(AtomicU64::new(0));
            let track_length = Arc::new(PublishedTrackLength::default());
            let ctx = AnalysisContext {
                event_tx: &outputs,
                waveform_job_tx: &waveform_job_tx,
                waveform_decode_active_token: &waveform_decode_active_token,
                spectrogram_cmd_tx: &cmd_tx,
                spectrogram_decode_generation: &generation,
                spectrogram_decode_columns_produced: &columns_produced,
                spectrogram_track_length: &track_length,
            };
            let mut state = playing_state(SpectrogramDisplayMode::Rolling, &a);
            state.active_session_effective_rate = 8_000;
            state.start_spectrogram_session(0.0, true, true, &ctx);
            if case == BeforeTheSwitch {
                // B was probed at A's rate, and has been replaced since.
                state.formats.insert(
                    b.clone(),
                    TrackFormat::Known {
                        sample_rate: 8_000,
                        channels: 1,
                    },
                    None,
                );
                state.handle_prepare_gapless_continuation(b.clone(), &ctx);
                assert_eq!(state.staged_continuation_path.as_ref(), Some(&b));
            } else {
                // Nothing tells B's format, as for a file only GStreamer
                // reads: the switch continues the timeline with it, and the
                // worker judges it.
                state.formats.insert(b.clone(), TrackFormat::Unknown, None);
                state.handle_command(
                    AnalysisCommand::SetTrack {
                        path: b.clone(),
                        reset_spectrogram: false,
                        track_token: 2,
                        gapless: true,
                    },
                    &ctx,
                );
                assert_eq!(state.worker_continuation.as_ref(), Some(&b), "{case:?}");
                if case == AfterTheSwitchCentered {
                    state.handle_command(
                        AnalysisCommand::SetSpectrogramDisplayMode(
                            SpectrogramDisplayMode::Centered,
                        ),
                        &ctx,
                    );
                }
            }
            // The worker starts now, and takes the commands queued behind
            // the session with it: the continuation is pending when the
            // session reaches A's end.
            let (reports_tx, reports) = unbounded();
            let worker = spawn_spectrogram_decode_worker(
                cmd_rx,
                outputs.clone(),
                Arc::clone(&generation),
                Arc::clone(&columns_produced),
                Arc::clone(&track_length),
                reports_tx,
                &SpectrogramWorkerStatus::default(),
            )
            .expect("worker");
            let chunk_of = |event| match event {
                AnalysisEvent::PrecomputedSpectrogramChunk(chunk) => chunk,
                other => panic!("not a chunk: {other:?}"),
            };
            // What reaches the UI of the chunks the worker sends, and the
            // chunks it sent with the rejection, which the relay has not
            // taken yet when the analysis thread handles it.
            let mut shown = Vec::new();
            let mut at_rejection = Vec::new();
            let (mut rejected, mut ended, mut b_opened) = (false, false, false);
            let deadline = Instant::now() + Duration::from_secs(10);
            while !(rejected
                && match case {
                    AfterTheSwitch => b_opened,
                    BeforeTheSwitch => true,
                    AfterTheSwitchCentered => ended,
                })
            {
                let report = reports
                    .recv_deadline(deadline)
                    .unwrap_or_else(|error| panic!("{case:?}: no report: {error}"));
                match &report {
                    SessionReport::ContinuationRejected { path, .. } => {
                        assert_eq!(path, &b, "{case:?}");
                        rejected = true;
                        let queued: Vec<_> = spectra_rx.try_iter().map(chunk_of).collect();
                        let last = queued
                            .iter()
                            .rposition(|chunk| chunk.column_count > 0)
                            .expect("A's columns");
                        shown.extend_from_slice(&queued[..last]);
                        at_rejection = queued[last..].to_vec();
                    }
                    SessionReport::Ended { .. } => ended = true,
                    SessionReport::Opened { track_token: 2, .. } => b_opened = true,
                    _ => {}
                }
                state.handle_session_report(report, &ctx);
                if rejected && case == AfterTheSwitch {
                    // The worker decodes B from where the restart sent it.
                    assert_eq!(state.worker_file.as_ref(), Some(&b), "{case:?}");
                }
            }
            // The relay drops a chunk of a generation older than the latest.
            let latest = generation.load(Ordering::Relaxed);
            let [last_column, end] = at_rejection.as_slice() else {
                panic!("{case:?}: the rejection's chunks: {at_rejection:?}");
            };
            // The last column, with A's end, and the end's finalize.
            let end_column = u32::from(last_column.column_count) + last_column.start_column_index;
            assert_eq!(last_column.track_token, 1, "{case:?}");
            assert_eq!(last_column.end_column, end_column, "{case:?}");
            assert!(
                end.complete && end.end_column == end_column,
                "{case:?}: {end:?}"
            );
            shown.extend(
                at_rejection
                    .into_iter()
                    .filter(|chunk| chunk.generation >= latest),
            );
            let history_end = shown
                .iter()
                .filter(|chunk| chunk.track_token == 1 && chunk.column_count > 0)
                .map(|chunk| chunk.start_column_index + u32::from(chunk.column_count))
                .max();
            assert_eq!(history_end, Some(end_column), "{case:?}: A's history");
            match case {
                AfterTheSwitch => {
                    // B's session keeps the history, and shows B after it.
                    let reset = loop {
                        let chunk = chunk_of(
                            spectra_rx
                                .recv_deadline(deadline)
                                .expect("B's session's reset"),
                        );
                        if chunk.track_token == 2 {
                            break chunk;
                        }
                    };
                    assert!(reset.buffer_reset && !reset.clear_history, "{reset:?}");
                    assert_eq!(reset.generation, latest);
                    assert_eq!(reset.sample_rate_hz, 16_000);
                }
                BeforeTheSwitch => {
                    // The outgoing track stays parked at its end, and the
                    // switch judges B again.
                    assert_eq!(state.staged_continuation_path, None);
                    assert_eq!(state.worker_file.as_ref(), Some(&a));
                }
                AfterTheSwitchCentered => {
                    // Nothing decodes B, so a seek in it starts a session.
                    assert_eq!(state.worker_file, None);
                    assert_eq!(state.worker_continuation, None);
                }
            }
            drop(cmd_tx);
            assert!(
                worker.join_by(Instant::now() + Duration::from_secs(10)),
                "{case:?}"
            );
            std::fs::remove_file(a).unwrap();
            std::fs::remove_file(b).unwrap();
        }
    }

    #[test]
    fn a_rolling_continuation_offsets_positions_to_where_the_worker_went_on() {
        // Playback's last position before a gapless switch falls short of
        // the end of the outgoing track, which is where the worker goes on
        // with the next file: position 0 of the file is there.
        let a = Path::new("/music/a.flac");
        let format = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 1,
        };
        let (last_position, continued_at) = (1_257.23, 1_257.45);
        let opened = |generation, track_token, path: &Path| SessionReport::Opened {
            generation,
            track_token,
            path: path.to_path_buf(),
            stamp: None,
            format,
            continued_at: Some(continued_at),
        };
        let forwarded = |channels: &TestChannels| -> Vec<f64> {
            channels
                .spectrogram_cmd_rx
                .try_iter()
                .filter_map(|command| match command {
                    SpectrogramWorkerCommand::PositionUpdate { position_seconds } => {
                        Some(position_seconds)
                    }
                    _ => None,
                })
                .collect()
        };
        // Repeat-One, and another track; staged early or continued at the
        // switch; opened by the worker before the switch or after it.
        for next in [a, Path::new("/music/b.flac")] {
            for (staged, opened_first) in [(true, true), (true, false), (false, false)] {
                let case = format!(
                    "{} staged={staged} opened_first={opened_first}",
                    next.display()
                );
                let channels = TestChannels::new();
                let ctx = channels.ctx();
                let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
                state.formats.insert(next.to_path_buf(), format, None);
                state.last_spectrogram_position = last_position;
                let generation = channels.generation.load(Ordering::Relaxed);
                if staged {
                    state.handle_prepare_gapless_continuation(next.to_path_buf(), &ctx);
                    assert!(
                        matches!(
                            channels.spectrogram_cmd_rx.try_recv(),
                            Ok(SpectrogramWorkerCommand::ContinueWithFile { track_token: 1, .. })
                        ),
                        "{case}"
                    );
                }
                if opened_first {
                    // The worker reached the end of the outgoing track first.
                    state.handle_session_report(opened(generation, 1, next), &ctx);
                }
                state.handle_track_change(next.to_path_buf(), false, true, 2, &ctx);
                let switch = channels.spectrogram_cmd_rx.try_recv();
                if staged {
                    assert!(
                        matches!(
                            switch,
                            Ok(SpectrogramWorkerCommand::UpdateTrackToken { track_token: 2 })
                        ),
                        "{case}: {switch:?}"
                    );
                } else {
                    assert!(
                        matches!(
                            switch,
                            Ok(SpectrogramWorkerCommand::ContinueWithFile { track_token: 2, .. })
                        ),
                        "{case}: {switch:?}"
                    );
                }
                if !opened_first {
                    // Until the worker reports where it went on, the
                    // outgoing track ends at its last position.
                    assert!(
                        (state.spectrogram_position_offset - last_position).abs() < 1e-9,
                        "{case}"
                    );
                    state.handle_command(AnalysisCommand::PositionUpdate(0.1), &ctx);
                    assert_eq!(forwarded(&channels), [last_position + 0.1], "{case}");
                    let token = if staged { 1 } else { 2 };
                    state.handle_session_report(opened(generation, token, next), &ctx);
                }
                assert!(
                    (state.spectrogram_position_offset - continued_at).abs() < 1e-9,
                    "{case}"
                );
                // Positions that step back after the switch stay in the
                // file, at or after its start.
                for position in [0.0, 0.23, 0.09] {
                    state.handle_command(AnalysisCommand::PositionUpdate(position), &ctx);
                }
                assert_eq!(
                    forwarded(&channels),
                    [continued_at, continued_at + 0.23, continued_at + 0.09],
                    "{case}"
                );
                // A later report of the same file, such as a stale one,
                // does not move the offset.
                state.handle_session_report(opened(generation, 2, next), &ctx);
                assert!(
                    (state.spectrogram_position_offset - continued_at).abs() < 1e-9,
                    "{case}"
                );
            }
        }
    }

    #[test]
    fn a_seek_before_the_worker_reaches_the_continuation_restarts_the_session() {
        // Playback switched to a continuation the worker has not opened yet,
        // or the worker may decode a staged successor: a Seek would move
        // the file it decodes, which the seek is not in.
        let (a, b) = (Path::new("/music/a.flac"), Path::new("/music/b.flac"));
        let format = TrackFormat::Known {
            sample_rate: 48_000,
            channels: 1,
        };
        for switched in [true, false] {
            let channels = TestChannels::new();
            let ctx = channels.ctx();
            let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
            state.formats.insert(b.to_path_buf(), format, None);
            state.last_spectrogram_position = 200.0;
            state.handle_prepare_gapless_continuation(b.to_path_buf(), &ctx);
            if switched {
                state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
            }
            let generation = channels.generation.load(Ordering::Relaxed);
            channels.spectrogram_cmd_rx.try_iter().for_each(drop);

            state.handle_command(AnalysisCommand::SeekPosition(5.0), &ctx);
            let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
            // A staged continuation is cancelled; the new session drops one
            // the switch made.
            let commands = if switched {
                commands.as_slice()
            } else {
                assert!(
                    matches!(
                        commands.first(),
                        Some(SpectrogramWorkerCommand::CancelPendingContinue)
                    ),
                    "{commands:?}"
                );
                &commands[1..]
            };
            let token = if switched { 2 } else { 1 };
            assert!(
                matches!(commands, [
                    SpectrogramWorkerCommand::NewTrack {
                        track_token, start_seconds, emit_initial_reset: true,
                        clear_history_on_reset: false, generation: g, ..
                    },
                ] if *track_token == token && (*start_seconds - 5.0).abs() < 1e-9 && *g > generation),
                "switched={switched}: {commands:?}"
            );
            assert_eq!(state.spectrogram_position_offset, 0.0);
            // What the superseded session reports changes nothing.
            state.handle_session_report(
                SessionReport::Opened {
                    generation,
                    track_token: 2,
                    path: b.to_path_buf(),
                    stamp: None,
                    format,
                    continued_at: Some(200.4),
                },
                &ctx,
            );
            assert_eq!(state.spectrogram_position_offset, 0.0);
            state.handle_command(AnalysisCommand::PositionUpdate(5.1), &ctx);
            assert!(matches!(
                channels.spectrogram_cmd_rx.try_recv(),
                Ok(SpectrogramWorkerCommand::PositionUpdate { position_seconds }) if position_seconds == 5.1
            ));
        }

        // Once the worker has opened the file playback switched to, a seek
        // reaches the session.
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, a);
        state.formats.insert(b.to_path_buf(), format, None);
        state.last_spectrogram_position = 200.0;
        state.handle_track_change(b.to_path_buf(), false, true, 2, &ctx);
        let generation = channels.generation.load(Ordering::Relaxed);
        state.handle_session_report(
            SessionReport::Opened {
                generation,
                track_token: 2,
                path: b.to_path_buf(),
                stamp: None,
                format,
                continued_at: Some(200.4),
            },
            &ctx,
        );
        channels.spectrogram_cmd_rx.try_iter().for_each(drop);
        state.handle_command(AnalysisCommand::SeekPosition(5.0), &ctx);
        let commands: Vec<_> = channels.spectrogram_cmd_rx.try_iter().collect();
        assert!(
            matches!(commands.as_slice(), [SpectrogramWorkerCommand::Seek { position_seconds }]
                if (*position_seconds - 5.0).abs() < 1e-9),
            "{commands:?}"
        );
    }

    #[test]
    fn only_a_failure_of_the_current_session_is_reported() {
        let path = Path::new("/music/broken.flac");
        let channels = TestChannels::new();
        let ctx = channels.ctx();
        let mut state = playing_state(SpectrogramDisplayMode::Rolling, path);
        let failed = |generation, track_token| SessionReport::Failed {
            generation,
            track_token,
            path: path.to_path_buf(),
            error: "decoding failed (bad data)".to_string(),
        };
        state.handle_session_report(failed(1, 1), &ctx);
        state.handle_session_report(failed(0, 7), &ctx);
        assert!(channels.event_rx.try_recv().is_err());
        state.handle_session_report(failed(0, 1), &ctx);
        assert!(matches!(
            channels.event_rx.try_recv(),
            Ok(AnalysisEvent::WorkerFailed(message))
                if message == "The spectrogram cannot show broken.flac: decoding failed (bad data)."
        ));
    }
}
