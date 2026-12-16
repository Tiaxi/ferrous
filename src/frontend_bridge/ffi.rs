// SPDX-License-Identifier: GPL-3.0-or-later

use crate::path_key::{into_path, native_path, path_key};
use std::collections::VecDeque;
use std::convert::Infallible;
use std::ffi::c_uchar;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, PoisonError};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

#[cfg(unix)]
use std::os::fd::RawFd;

use super::imports::{ImportGate, RenamedDetails};
use super::keyboard_shortcuts::{self, KeyboardShortcuts};
use super::queue_columns::{self, QueueColumnWidths};
use super::queue_relay::{QueueBatch, QueueRelay};
use super::window_layout::{self, WindowGeometry, WindowLayout};
use super::{
    log_undelivered, BridgeAnalysisCommand, BridgeCommand, BridgeError, BridgeEvent,
    BridgeLibraryCommand, BridgePlaybackCommand, BridgeQueueCommand, BridgeSearchResultRowType,
    BridgeSearchResultsFrame, BridgeSettingsCommand, BridgeSnapshot, BridgeThread, ErrorCategory,
    FrontendBridgeHandle, LibraryQueueItem, LibrarySortMode, QueuePlacement, QueueSearchFrame,
    QueueUndoState, QuitSaveFailure, RowsMove, ViewerFullscreenMode, BRIDGE_SHUTDOWN_TIMEOUT,
    QUIT_SAVE_REASONS_MAX,
};
use crate::analysis::{
    AnalysisEvent, ColumnPlacement, PrecomputedSpectrogramChunk, SpectrogramDisplayMode,
    SpectrogramStops, SpectrogramViewMode,
};
use crate::library::{track_file_fingerprint, TrackRefresh};
use crate::panic_guard;
#[cfg(test)]
use crate::panic_guard::test_hooks;
use crate::playback::{
    AudioDevice, AudioOutput, GainChoice, PathRenames, PlaybackState, RepeatMode, ReplayGainMode,
    ReplayGainReport, ReplayGainSettings,
};
use crate::properties;
use crate::tag_editor;

const ANALYSIS_FRAME_MAGIC: u8 = 0xA1;
/// The bytes of an analysis frame before its peaks; `BridgeClient.cpp`'s
/// `kAnalysisFrameHeaderBytes` matches it.
const ANALYSIS_FRAME_HEADER: usize = 29;
const PRECOMPUTED_SPECTROGRAM_MAGIC: u8 = 0xA2;
const ANALYSIS_FLAG_WAVEFORM: u8 = 0x01;
const ANALYSIS_FLAG_WAVEFORM_COMPLETE: u8 = 0x08;
/// The file is cut off where the waveform's coverage ends.
const ANALYSIS_FLAG_WAVEFORM_ENDS_EARLY: u8 = 0x10;
/// Errors waiting for the UI past this many give way, oldest first, to one
/// entry that counts them.
const MAX_PENDING_ERRORS: usize = 32;
const MAX_PENDING_ANALYSIS_FRAMES: usize = 24;
const MAX_PENDING_PRECOMPUTED_SPECTROGRAM: usize = 64;
const MAX_PENDING_LIBRARY_TREES: usize = 1;
const MAX_PENDING_SEARCH_RESULTS: usize = 2;
const MAX_PENDING_SPECTROGRAM_BYTES: usize = 16 * 1024 * 1024;
/// What the UI shows when the bridge thread ends without stopping normally.
const BACKEND_STOPPED_MESSAGE: &str =
    "The playback engine stopped unexpectedly. Restart Ferrous to continue.";

/// A command is a u16 id, a u32 payload length, and the payload. Strings in
/// it, and in every frame sent to the UI, are a u32 byte length and UTF-8;
/// lists of strings or indices start with a u32 count. The payload bound
/// matches `kMaxCommandPayloadBytes` in `ui/src/BinaryBridgeCodec.h`.
const COMMAND_HEADER_BYTES: usize = 6;
const MAX_COMMAND_PAYLOAD_BYTES: usize = 8 * 1024 * 1024;

const SNAPSHOT_MAGIC: u32 = 0xFE55_0001;
const SECTION_PLAYBACK: u16 = 1 << 0;
const SECTION_QUEUE: u16 = 1 << 1;
const SECTION_LIBRARY_META: u16 = 1 << 2;
const _SECTION_LIBRARY_TREE_RESERVED: u16 = 1 << 3;
const SECTION_METADATA: u16 = 1 << 4;
const SECTION_SETTINGS: u16 = 1 << 5;
const SECTION_ERROR: u16 = 1 << 6;
const SECTION_STOPPED: u16 = 1 << 7;
const SECTION_LASTFM: u16 = 1 << 8;
/// The request ID, result, failed subjects, reasons and detail, as laid
/// out by [`encode_state_saved_event`].
const SECTION_STATE_SAVED: u16 = 1 << 9;
/// The queue change the UI can undo: the u64 ID to undo it with (0 for
/// none), a u8 kind (1 cleared, 2 removed, 3 replaced, 4 moved; 0 for none) and the
/// u32 count of tracks the change took. Then the latest undo: the u64 ID it
/// undid (0 for none), the u64 queue revision it left, and a u32 count of
/// (u32 start, u32 count) ranges of the rows it brought back, ascending.
/// Every snapshot carries it.
const SECTION_QUEUE_UNDO: u16 = 1 << 10;
/// The window layout saved in the settings, sent once at startup: the
/// fields of the command that sets it, see [`read_window_layout`], then the
/// queue's column widths as [`read_queue_column_widths`] reads them. The
/// settings section ends with the widths too, then the u32 generation of the
/// latest widths the UI sent.
const SECTION_WINDOW_LAYOUT: u16 = 1 << 11;
/// The queue rows marked to play next: the u64 queue revision the rows
/// belong to, then a u32 count of u32 rows, in the order they play. It is
/// sent when the marks change, and with every queue section, so the UI
/// numbers the rows the queue section leaves.
const SECTION_PLAY_NEXT: u16 = 1 << 12;
/// The rows of the queue a Find in Queue query found, in a packet of its
/// own: the u32 seq of the query, the u64 queue revision the rows belong
/// to, the best row (`u32::MAX` for none), then a u32 count of u32 rows,
/// ascending. See [`encode_queue_search_event`].
const SECTION_QUEUE_SEARCH: u16 = 1 << 13;
/// One save at a time: u8 outcome (0 saved, 1 stale queue, 2 write failure)
/// followed by the diagnostic detail for a write failure.
const SECTION_PLAYLIST_SAVED: u16 = 1 << 14;

#[cfg(unix)]
fn create_nonblocking_pipe() -> Option<(RawFd, RawFd)> {
    let mut fds = [0; 2];
    // SAFETY: `fds` is a writable array of the two descriptors `pipe2` fills.
    let rc = unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) };
    if rc != 0 {
        return None;
    }
    Some((fds[0], fds[1]))
}

#[cfg(not(unix))]
fn create_nonblocking_pipe() -> Option<(i32, i32)> {
    None
}

#[derive(Default)]
struct AnalysisDelta {
    /// Whether the waveform or its coverage changed since the last frame.
    changed: bool,
    sample_rate_hz: u32,
    frame_seq: u32,
    waveform_changed: bool,
    /// Whether the overview is whole and empty: the frame carries its peaks,
    /// none, so that the UI drops those of the track before, which it keeps
    /// until the next track's come.
    waveform_whole_and_empty: bool,
    waveform_coverage_millis: u32,
    /// The analysis frame's flags for how far the waveform reaches.
    waveform_end_flags: u8,
    /// The track the waveform state is of.
    track_token: u64,
    waveform_peaks_u8: Vec<u8>,
}

#[derive(Default)]
struct AnalysisEmitState {
    last_waveform_peaks: Vec<f32>,
    last_waveform_coverage_millis: u32,
    last_waveform_complete: bool,
    last_waveform_ends_early: bool,
    last_track_token: u64,
    analysis_frame_seq: u32,
}

struct LibraryTreeFrame {
    version: u32,
    bytes: Vec<u8>,
}

struct SearchResultsFrame {
    seq: u32,
    bytes: Vec<u8>,
}

struct PendingPrecomputedSpectrogramFrame {
    generation: u64,
    bytes: Vec<u8>,
}

/// The sections of a snapshot packet, in the order of their bits, which is
/// the order the UI reads them in.
type SnapshotSections = Vec<(u16, Vec<u8>)>;

/// An event waiting for the UI in the binary event queue. Each holds the
/// finished packet, so the UI's pop only hands it over.
enum PendingBinaryEvent {
    /// A packet the UI must receive, such as a save's answer or the
    /// bridge's stop.
    Packet(Vec<u8>),
    /// An error, and its packet. Past [`MAX_PENDING_ERRORS`], the oldest
    /// give way to [`PendingBinaryEvent::EarlierErrors`].
    Error(Vec<u8>, BridgeError),
    /// How many errors gave way to newer ones, and the packet that says so.
    EarlierErrors { count: usize, packet: Vec<u8> },
    /// The newest snapshot. At most one waits at a time: the relay takes it
    /// back and merges it into the next one.
    Snapshot(Vec<u8>),
}

struct FfiRuntime {
    command_tx: crossbeam_channel::Sender<BridgeCommand>,
    #[cfg(test)]
    encoder: FfiEncoder,
    pending_binary_events: VecDeque<PendingBinaryEvent>,
    pending_analysis_frames: VecDeque<Vec<u8>>,
    pending_precomputed_spectrogram: VecDeque<PendingPrecomputedSpectrogramFrame>,
    latest_precomputed_generation: u64,
    pending_spectrogram_bytes: usize,
    pending_library_trees: VecDeque<LibraryTreeFrame>,
    pending_search_results: VecDeque<SearchResultsFrame>,
    next_tree_version: u32,
    wake_read_fd: i32,
    wake_write_fd: i32,
    wake_signaled: bool,
    stopped: bool,
}

/// The errors still queued when the bridge goes away never reach the UI,
/// which logs those it shows, so they are logged here: those of the backend's
/// shutdown, for example, come after the UI stopped taking events.
impl Drop for FfiRuntime {
    fn drop(&mut self) {
        for event in &self.pending_binary_events {
            if let PendingBinaryEvent::Error(_, error) = event {
                log_undelivered(error);
            }
        }
    }
}

impl FfiRuntime {
    fn new(
        command_tx: crossbeam_channel::Sender<BridgeCommand>,
        wake_read_fd: i32,
        wake_write_fd: i32,
    ) -> Self {
        Self {
            command_tx,
            #[cfg(test)]
            encoder: FfiEncoder::default(),
            pending_binary_events: VecDeque::new(),
            pending_analysis_frames: VecDeque::with_capacity(MAX_PENDING_ANALYSIS_FRAMES),
            pending_precomputed_spectrogram: VecDeque::with_capacity(
                MAX_PENDING_PRECOMPUTED_SPECTROGRAM,
            ),
            latest_precomputed_generation: 0,
            pending_spectrogram_bytes: 0,
            pending_library_trees: VecDeque::with_capacity(MAX_PENDING_LIBRARY_TREES),
            pending_search_results: VecDeque::with_capacity(MAX_PENDING_SEARCH_RESULTS),
            next_tree_version: 1,
            wake_read_fd,
            wake_write_fd,
            wake_signaled: false,
            stopped: false,
        }
    }

    fn has_pending_queues(&self) -> bool {
        !self.pending_binary_events.is_empty()
            || !self.pending_analysis_frames.is_empty()
            || !self.pending_precomputed_spectrogram.is_empty()
            || !self.pending_library_trees.is_empty()
            || !self.pending_search_results.is_empty()
    }

    #[cfg(unix)]
    fn signal_wakeup_if_needed(&mut self) {
        if self.wake_signaled || !self.has_pending_queues() || self.wake_write_fd < 0 {
            return;
        }

        let byte = [1u8; 1];
        loop {
            // SAFETY: `byte` is readable for its length, and the descriptor is
            // the pipe this runtime owns until `close_wakeup_pipe`.
            let written =
                unsafe { libc::write(self.wake_write_fd, byte.as_ptr().cast(), byte.len()) };
            if written == 1 {
                self.wake_signaled = true;
                return;
            }
            if written >= 0 {
                self.wake_signaled = true;
                return;
            }
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or_default();
            if err == libc::EINTR {
                continue;
            }
            if err == libc::EAGAIN || err == libc::EWOULDBLOCK {
                self.wake_signaled = true;
            }
            return;
        }
    }

    #[cfg(not(unix))]
    fn signal_wakeup_if_needed(&mut self) {}

    #[cfg(unix)]
    fn ack_wakeup(&mut self) {
        if self.wake_read_fd < 0 {
            return;
        }

        let mut buffer = [0u8; 64];
        loop {
            // SAFETY: `buffer` is writable for its length, and the descriptor
            // is the pipe this runtime owns until `close_wakeup_pipe`.
            let read =
                unsafe { libc::read(self.wake_read_fd, buffer.as_mut_ptr().cast(), buffer.len()) };
            if read > 0 {
                continue;
            }
            if read == 0 {
                break;
            }
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or_default();
            if err == libc::EINTR {
                continue;
            }
            if err == libc::EAGAIN || err == libc::EWOULDBLOCK {
                break;
            }
            break;
        }

        self.wake_signaled = false;
        self.signal_wakeup_if_needed();
    }

    #[cfg(not(unix))]
    fn ack_wakeup(&mut self) {}

    fn close_wakeup_pipe(&mut self) {
        #[cfg(unix)]
        {
            if self.wake_read_fd >= 0 {
                // SAFETY: The runtime owns this descriptor and forgets it here,
                // so it is closed once.
                unsafe { libc::close(self.wake_read_fd) };
                self.wake_read_fd = -1;
            }
            if self.wake_write_fd >= 0 {
                // SAFETY: The runtime owns this descriptor and forgets it here,
                // so it is closed once.
                unsafe { libc::close(self.wake_write_fd) };
                self.wake_write_fd = -1;
            }
        }
    }

    fn push_pending_binary_event(&mut self, event: PendingBinaryEvent) {
        let was_empty = !self.has_pending_queues();
        self.pending_binary_events.push_back(event);
        if was_empty {
            self.signal_wakeup_if_needed();
        }
    }

    /// Queue a packet the UI must receive. Nothing drops it: these are the
    /// answers to save requests and the bridge's stop, which are few.
    fn push_binary_event(&mut self, payload: Vec<u8>) {
        if payload.is_empty() {
            return;
        }
        self.push_pending_binary_event(PendingBinaryEvent::Packet(payload));
    }

    /// Queue an error. If the UI has not taken the last
    /// [`MAX_PENDING_ERRORS`], the oldest gives way to the count of earlier
    /// errors, so the UI still hears that they happened.
    fn push_error(&mut self, packet: Vec<u8>, error: BridgeError) {
        let errors = self
            .pending_binary_events
            .iter()
            .filter(|event| matches!(event, PendingBinaryEvent::Error(..)))
            .count();
        if errors >= MAX_PENDING_ERRORS {
            self.collapse_oldest_error();
        }
        self.push_pending_binary_event(PendingBinaryEvent::Error(packet, error));
    }

    fn collapse_oldest_error(&mut self) {
        let Some(oldest) = self
            .pending_binary_events
            .iter()
            .position(|event| matches!(event, PendingBinaryEvent::Error(..)))
        else {
            return;
        };
        // The UI never sees it, so it does not log it either.
        if let Some(PendingBinaryEvent::Error(_, error)) = self.pending_binary_events.get(oldest) {
            log_undelivered(error);
        }
        // The count takes the place of the first error it stands for, so it
        // comes before the errors that are still shown.
        let earlier = self.pending_binary_events.iter_mut().find_map(|event| {
            if let PendingBinaryEvent::EarlierErrors { count, packet } = event {
                Some((count, packet))
            } else {
                None
            }
        });
        if let Some((count, packet)) = earlier {
            *count += 1;
            *packet = encode_earlier_errors_event(*count);
            self.pending_binary_events.remove(oldest);
        } else {
            self.pending_binary_events[oldest] = PendingBinaryEvent::EarlierErrors {
                count: 1,
                packet: encode_earlier_errors_event(1),
            };
        }
    }

    /// Take back the snapshot the UI has not taken yet, for the relay to
    /// merge into a newer one.
    fn take_pending_snapshot(&mut self) -> Option<Vec<u8>> {
        let index = self
            .pending_binary_events
            .iter()
            .position(|event| matches!(event, PendingBinaryEvent::Snapshot(_)))?;
        match self.pending_binary_events.remove(index)? {
            PendingBinaryEvent::Snapshot(packet) => Some(packet),
            _ => None,
        }
    }

    /// Queue a snapshot the relay has merged with the one it took back.
    fn push_snapshot(&mut self, packet: Vec<u8>) {
        self.push_pending_binary_event(PendingBinaryEvent::Snapshot(packet));
    }

    fn push_analysis_frame(&mut self, frame: Vec<u8>) {
        if frame.is_empty() {
            return;
        }
        let was_empty = !self.has_pending_queues();
        while self.pending_analysis_frames.len() >= MAX_PENDING_ANALYSIS_FRAMES {
            self.pending_analysis_frames.pop_front();
        }
        self.pending_analysis_frames.push_back(frame);
        if was_empty {
            self.signal_wakeup_if_needed();
        }
    }

    fn advance_spectral_generation(&mut self, generation: u64) {
        if generation > self.latest_precomputed_generation {
            self.latest_precomputed_generation = generation;
            self.pending_precomputed_spectrogram
                .retain(|frame| frame.generation == 0 || frame.generation >= generation);
            self.pending_spectrogram_bytes = self
                .pending_precomputed_spectrogram
                .iter()
                .map(|frame| frame.bytes.len())
                .sum();
        }
    }

    fn push_precomputed_frame(&mut self, generation: u64, frame: Vec<u8>) {
        if generation != 0 && generation < self.latest_precomputed_generation {
            return;
        }
        self.advance_spectral_generation(generation);

        if frame.is_empty() {
            return;
        }
        let was_empty = !self.has_pending_queues();
        // Precomputed spectrogram chunks form a lossless column stream. Under
        // rapid restarts, purge stale generations but never drop the prefix of
        // the active generation; missing early columns render as sparse views.
        while self.pending_precomputed_spectrogram.len() >= MAX_PENDING_PRECOMPUTED_SPECTROGRAM {
            let Some(front) = self.pending_precomputed_spectrogram.front() else {
                break;
            };
            if generation != 0 && front.generation != 0 && front.generation >= generation {
                break;
            }
            if let Some(frame) = self.pending_precomputed_spectrogram.pop_front() {
                self.pending_spectrogram_bytes -= frame.bytes.len();
            }
        }
        self.pending_spectrogram_bytes += frame.len();
        self.pending_precomputed_spectrogram
            .push_back(PendingPrecomputedSpectrogramFrame {
                generation,
                bytes: frame,
            });
        if was_empty {
            self.signal_wakeup_if_needed();
        }
    }

    fn pop_precomputed_spectrogram(&mut self) -> Option<Vec<u8>> {
        let frame = self.pending_precomputed_spectrogram.pop_front()?;
        self.pending_spectrogram_bytes -= frame.bytes.len();
        Some(frame.bytes)
    }

    fn push_library_tree_frame(&mut self, payload: Vec<u8>) {
        let was_empty = !self.has_pending_queues();
        let version = self.next_tree_version;
        self.next_tree_version = self.next_tree_version.wrapping_add(1).max(1);
        let frame = LibraryTreeFrame {
            version,
            bytes: payload,
        };
        while self.pending_library_trees.len() >= MAX_PENDING_LIBRARY_TREES {
            self.pending_library_trees.pop_front();
        }
        self.pending_library_trees.push_back(frame);
        if was_empty {
            self.signal_wakeup_if_needed();
        }
    }

    fn push_search_results_frame(&mut self, seq: u32, bytes: Vec<u8>) {
        if bytes.is_empty() {
            return;
        }
        let was_empty = !self.has_pending_queues();
        // Search result frames are superseded by newer seq values.
        // Keep latest-only to avoid backlogging stale UI apply work.
        self.pending_search_results.clear();
        self.pending_search_results
            .push_back(SearchResultsFrame { seq, bytes });
        if was_empty {
            self.signal_wakeup_if_needed();
        }
    }

    /// Send a parsed command to the bridge. Reports a command that did not
    /// parse, or a bridge that can no longer take commands, to the UI.
    fn send_command(&mut self, parsed: Result<Option<BridgeCommand>, String>) -> bool {
        match parsed {
            Ok(None) => true,
            Ok(Some(cmd)) => {
                if self.command_tx.send(cmd).is_ok() {
                    return true;
                }
                // The bridge thread has ended, so the command was lost.
                self.fail(BACKEND_STOPPED_MESSAGE);
                false
            }
            Err(message) => {
                let error = BridgeError::error(ErrorCategory::System, message);
                self.push_error(encode_error_event(&error), error);
                false
            }
        }
    }

    /// Tell the UI that the bridge has stopped and why, unless it stopped
    /// already, normally or not.
    fn fail(&mut self, message: &str) {
        if self.stopped {
            return;
        }
        self.stopped = true;
        self.push_binary_event(encode_failure_event(message));
    }

    /// Restore the runtime's invariants after a panic while it was locked.
    ///
    /// The queues stay valid through a panic, but the byte count of the
    /// spectrogram queue may lag a push or pop, and the wake pipe may not
    /// have been signalled for queued work.
    fn recover_after_panic(&mut self) {
        self.pending_spectrogram_bytes = self
            .pending_precomputed_spectrogram
            .iter()
            .map(|frame| frame.bytes.len())
            .sum();
        self.wake_signaled = false;
        self.signal_wakeup_if_needed();
    }

    #[cfg(test)]
    fn process_bridge_events<I>(&mut self, events: I)
    where
        I: IntoIterator<Item = BridgeEvent>,
    {
        let prepared = self.encoder.prepare(events);
        let snapshot = prepared.snapshot.map(|sections| {
            let older = self.take_pending_snapshot();
            self.encoder.merge_with_pending(sections, older.as_deref())
        });
        self.publish(prepared.events, snapshot);
    }

    /// Queue the relay's finished buffers, the snapshot last.
    fn publish(&mut self, events: Vec<PreparedEvent>, snapshot: Option<Vec<u8>>) {
        for event in events {
            match event {
                PreparedEvent::Binary(bytes) => self.push_binary_event(bytes),
                PreparedEvent::Error(bytes, error) => self.push_error(bytes, error),
                PreparedEvent::Analysis(bytes) => self.push_analysis_frame(bytes),
                PreparedEvent::Tree(bytes) => self.push_library_tree_frame(bytes),
                PreparedEvent::Search(seq, bytes) => self.push_search_results_frame(seq, bytes),
                PreparedEvent::Precomputed(generation, bytes) => {
                    self.push_precomputed_frame(generation, bytes);
                }
                PreparedEvent::Stopped => {
                    self.stopped = true;
                }
            }
        }
        if let Some(packet) = snapshot {
            self.push_snapshot(packet);
        }
    }

    fn pop_binary_event(&mut self) -> Option<Vec<u8>> {
        Some(match self.pending_binary_events.pop_front()? {
            PendingBinaryEvent::Packet(packet)
            | PendingBinaryEvent::Error(packet, _)
            | PendingBinaryEvent::EarlierErrors { packet, .. }
            | PendingBinaryEvent::Snapshot(packet) => packet,
        })
    }

    fn pop_analysis_frame(&mut self) -> Option<Vec<u8>> {
        self.pending_analysis_frames.pop_front()
    }

    fn pop_library_tree_frame(&mut self) -> Option<LibraryTreeFrame> {
        self.pending_library_trees.pop_front()
    }

    fn pop_search_results_frame(&mut self) -> Option<SearchResultsFrame> {
        self.pending_search_results.pop_front()
    }
}

/// What the relay prepared from a batch of bridge events.
struct Prepared {
    events: Vec<PreparedEvent>,
    /// The batch's snapshot, which still has to be merged with the one
    /// waiting for the UI.
    snapshot: Option<SnapshotSections>,
}

enum PreparedEvent {
    Binary(Vec<u8>),
    Error(Vec<u8>, BridgeError),
    Analysis(Vec<u8>),
    Tree(Vec<u8>),
    Search(u32, Vec<u8>),
    Precomputed(u64, Vec<u8>),
    Stopped,
}

#[derive(Default)]
struct FfiEncoder {
    analysis_state: AnalysisEmitState,
    queue: QueueRelay,
    stopped: bool,
    /// The marks the last play-next section carried.
    play_next_sent: Option<Arc<[usize]>>,
}

impl FfiEncoder {
    fn prepare<I>(&mut self, events: I) -> Prepared
    where
        I: IntoIterator<Item = BridgeEvent>,
    {
        let mut prepared = Vec::new();
        if self.stopped {
            return Prepared {
                events: prepared,
                snapshot: None,
            };
        }

        let mut latest_snapshot: Option<BridgeSnapshot> = None;
        // Every snapshot's queue update, in order: none may be lost.
        let mut queue_batch: Option<QueueBatch> = None;
        // The latest tree, framed with the view state it was sent with.
        let mut latest_tree: Option<Vec<u8>> = None;
        for event in events {
            match event {
                BridgeEvent::Snapshot(snapshot) => {
                    if let Some(tree_bytes) = snapshot.pre_built_tree_bytes.as_ref() {
                        latest_tree = Some(encode_library_tree_frame(&snapshot, tree_bytes));
                    }
                    self.queue.apply(&snapshot, &mut queue_batch);
                    latest_snapshot = Some(*snapshot);
                }
                BridgeEvent::PrecomputedSpectrogramChunk(chunk) => {
                    prepared.push(PreparedEvent::Precomputed(
                        chunk.generation,
                        encode_precomputed_spectrogram_chunk(&chunk),
                    ));
                }
                BridgeEvent::Error(error) => {
                    prepared.push(PreparedEvent::Error(encode_error_event(&error), error));
                }
                BridgeEvent::SearchResults(frame) => {
                    prepared.push(PreparedEvent::Search(
                        frame.seq,
                        encode_search_results_frame(&frame),
                    ));
                }
                BridgeEvent::PlaylistSaved(result) => {
                    prepared.push(PreparedEvent::Binary(encode_playlist_saved_event(&result)));
                }
                BridgeEvent::QueueSearchResults(frame) => {
                    prepared.push(PreparedEvent::Binary(encode_queue_search_event(&frame)));
                }
                BridgeEvent::Stopped => {
                    self.stopped = true;
                    prepared.push(PreparedEvent::Binary(encode_stopped_event()));
                    prepared.push(PreparedEvent::Stopped);
                }
                BridgeEvent::Failed(message) => {
                    self.stopped = true;
                    prepared.push(PreparedEvent::Binary(encode_failure_event(&message)));
                    prepared.push(PreparedEvent::Stopped);
                }
                BridgeEvent::StateSaved { request_id, result } => {
                    prepared.push(PreparedEvent::Binary(encode_state_saved_event(
                        request_id, &result,
                    )));
                }
                BridgeEvent::WindowLayout {
                    layout,
                    queue_columns,
                    keyboard_shortcuts,
                } => {
                    prepared.push(PreparedEvent::Binary(encode_window_layout_event(
                        &layout,
                        &queue_columns,
                        &keyboard_shortcuts,
                    )));
                }
            }
        }

        if let Some(frame) = latest_tree {
            prepared.push(PreparedEvent::Tree(frame));
        }
        let mut sections = None;
        if let Some(snapshot) = latest_snapshot {
            let analysis_delta = compute_analysis_delta(&snapshot, &mut self.analysis_state);
            prepared.push(PreparedEvent::Analysis(encode_analysis_frame(
                &analysis_delta,
            )));
            let queue_section = queue_batch.map(|batch| self.queue.section(batch, &snapshot));
            let marks = &snapshot.playback.play_next;
            let play_next_section = (queue_section.is_some()
                || self.play_next_sent.as_deref() != Some(&**marks))
            .then(|| {
                self.play_next_sent = Some(Arc::clone(marks));
                encode_play_next_section(&snapshot)
            });
            sections = Some(snapshot_sections(
                &snapshot,
                queue_section,
                play_next_section,
            ));
        }
        Prepared {
            events: prepared,
            snapshot: sections,
        }
    }

    /// The packet for a snapshot that replaces `older`, which the UI has
    /// not taken; see [`merge_snapshot`]. A queue delta in `newer` builds on
    /// the queue `older` leaves, so the two become one.
    fn merge_with_pending(&self, mut newer: SnapshotSections, older: Option<&[u8]>) -> Vec<u8> {
        if let Some(older) = older {
            let older_queue = split_packet(older)
                .into_iter()
                .find(|(bit, _)| *bit == SECTION_QUEUE);
            let newer_queue = newer.iter_mut().find(|(bit, _)| *bit == SECTION_QUEUE);
            if let (Some((_, older_queue)), Some((_, newer_queue))) = (older_queue, newer_queue) {
                *newer_queue = self.queue.merge(newer_queue, older_queue);
            }
        }
        merge_snapshot(&newer, older)
    }
}

// Receiver is consumed by this thread's main loop — ownership transfer is intentional.
#[allow(clippy::needless_pass_by_value)]
fn run_ffi_relay_loop(shared: Arc<FfiShared>, event_rx: crossbeam_channel::Receiver<BridgeEvent>) {
    let mut encoder = FfiEncoder::default();
    loop {
        if shared.stop_requested.load(Ordering::Relaxed) {
            break;
        }

        // Sleeps until the bridge has something for the UI, or until the
        // relay is told to stop.
        let received = crossbeam_channel::select! {
            recv(shared.stop_rx) -> _ => break,
            recv(event_rx) -> event => event,
        };
        let Ok(first_event) = received else {
            // The bridge sends `Stopped` or `Failed` before it drops the
            // channel, so a channel closed without either means the bridge
            // thread ended abnormally.
            shared.lock_runtime().fail(BACKEND_STOPPED_MESSAGE);
            break;
        };

        let mut events = vec![first_event];
        events.extend(event_rx.try_iter().take(63));
        let published = panic_guard::catch("the bridge event relay", || {
            prepare_and_publish(&shared, &mut encoder, events);
        });
        if let Err(message) = published {
            // Without the relay the UI hears nothing more from the bridge, so
            // stop the bridge too and show the UI why.
            let mut runtime = shared.lock_runtime();
            runtime.fail(&super::engine_stopped_after(&message));
            let _ = runtime.command_tx.send(BridgeCommand::Shutdown);
            drop(runtime);
            shared.request_stop();
            break;
        }
        if encoder.stopped {
            shared.request_stop();
            break;
        }
    }
    // The relay stops once the bridge has, or when told to; the errors it
    // has not taken by then never reach the UI, so they are logged here.
    for event in event_rx.try_iter() {
        if let BridgeEvent::Error(error) = event {
            log_undelivered(&error);
        }
    }
}

// Dedicated spectral relay may wait for UI consumption; control publication never waits here.
fn run_spectral_relay(shared: &FfiShared, event_rx: &crossbeam_channel::Receiver<AnalysisEvent>) {
    let relayed = panic_guard::catch("the spectrogram relay", || {
        relay_spectral_events(shared, event_rx);
    });
    if let Err(message) = relayed {
        // Playback goes on; only the spectrogram stops updating.
        let error = BridgeError::error(
            ErrorCategory::Analysis,
            format!("The spectrogram stopped updating after an {message}."),
        );
        shared
            .lock_runtime()
            .push_error(encode_error_event(&error), error);
    }
}

fn relay_spectral_events(
    shared: &FfiShared,
    event_rx: &crossbeam_channel::Receiver<AnalysisEvent>,
) {
    while !shared.stop_requested.load(Ordering::Relaxed) {
        let event = crossbeam_channel::select! {
            recv(shared.stop_rx) -> _ => return,
            recv(event_rx) -> event => match event { Ok(event) => event, Err(_) => return },
        };
        let AnalysisEvent::PrecomputedSpectrogramChunk(chunk) = event else {
            continue;
        };
        let bytes = encode_precomputed_spectrogram_chunk(&chunk);
        let mut runtime = shared.lock_runtime();
        loop {
            runtime.advance_spectral_generation(shared.spectral_generation.load(Ordering::Relaxed));
            if shared.stop_requested.load(Ordering::Relaxed) {
                return;
            }
            if chunk.generation != 0 && chunk.generation < runtime.latest_precomputed_generation {
                break;
            }
            if runtime.pending_spectrogram_bytes + bytes.len() <= MAX_PENDING_SPECTROGRAM_BYTES {
                break;
            }
            // A poisoned runtime is repaired by the next `lock_runtime`; the
            // queues this loop reads stay valid meanwhile.
            let (guard, _) = shared
                .spectral_space
                .wait_timeout(runtime, Duration::from_millis(50))
                .unwrap_or_else(PoisonError::into_inner);
            runtime = guard;
        }
        runtime.push_precomputed_frame(chunk.generation, bytes);
    }
}

fn prepare_and_publish(
    shared: &FfiShared,
    encoder: &mut FfiEncoder,
    events: impl IntoIterator<Item = BridgeEvent>,
) {
    // Serialization and metadata indexing belong exclusively to the relay thread.
    // The UI mutex protects only publication and removal of completed buffers.
    let prepared = encoder.prepare(events);
    // Merging copies the sections of the snapshot the UI has not taken,
    // which may hold a large queue, so it happens without the lock. Taken
    // back, that snapshot cannot also reach the UI.
    let snapshot = prepared.snapshot.map(|sections| {
        let older = shared.lock_runtime().take_pending_snapshot();
        encoder.merge_with_pending(sections, older.as_deref())
    });
    shared.lock_runtime().publish(prepared.events, snapshot);
}

#[repr(C)]
struct FfiShared {
    runtime: Mutex<FfiRuntime>,
    stop_requested: AtomicBool,
    spectral_space: Condvar,
    spectral_generation: Arc<AtomicU64>,
    spectrogram_stops: Arc<SpectrogramStops>,
    /// Dropped to stop the relays, which wakes every receiver of
    /// `stop_rx`, at once and from then on. Nothing is ever sent on it.
    stop_tx: Mutex<Option<crossbeam_channel::Sender<Infallible>>>,
    stop_rx: crossbeam_channel::Receiver<Infallible>,
}

impl FfiShared {
    fn new(
        runtime: FfiRuntime,
        spectral_generation: Arc<AtomicU64>,
        spectrogram_stops: Arc<SpectrogramStops>,
    ) -> Self {
        let (stop_tx, stop_rx) = crossbeam_channel::bounded(0);
        Self {
            runtime: Mutex::new(runtime),
            stop_requested: AtomicBool::new(false),
            spectral_space: Condvar::new(),
            spectral_generation,
            spectrogram_stops,
            stop_tx: Mutex::new(Some(stop_tx)),
            stop_rx,
        }
    }

    /// Lock the runtime, repairing it if a panic poisoned the lock, so one
    /// failed call does not disable every later one.
    fn lock_runtime(&self) -> MutexGuard<'_, FfiRuntime> {
        self.runtime.lock().unwrap_or_else(|poisoned| {
            let mut runtime = poisoned.into_inner();
            runtime.recover_after_panic();
            self.runtime.clear_poison();
            runtime
        })
    }

    fn request_stop(&self) {
        self.stop_requested.store(true, Ordering::Relaxed);
        drop(
            self.stop_tx
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .take(),
        );
        self.spectral_space.notify_all();
    }
}

#[repr(C)]
pub struct FerrousFfiBridge {
    shared: Arc<FfiShared>,
    import_gate: Arc<ImportGate>,
    bridge_thread: Option<BridgeThread>,
    /// How long [`Self::shutdown`] waits for the bridge thread.
    shutdown_timeout: Duration,
    relay_thread: Option<JoinHandle<()>>,
    spectral_relay_thread: Option<JoinHandle<()>>,
}

impl FerrousFfiBridge {
    /// Stop the bridge, waiting up to `shutdown_timeout` for it to save
    /// the settings, the session, and Last.fm's queue, and then stop the
    /// relays. Returns false if one of them was not saved, or if the bridge
    /// thread was still running at the bound; it is left running then, so
    /// the app's exit is not held up.
    fn shutdown(&mut self) -> bool {
        // The relays keep draining the bridge's output meanwhile, so it
        // never waits on a full channel.
        let _ = self
            .shared
            .lock_runtime()
            .command_tx
            .send(BridgeCommand::Shutdown);
        let finished = self
            .bridge_thread
            .take()
            .is_none_or(|thread| thread.join_by(Instant::now() + self.shutdown_timeout));
        self.shared.request_stop();
        for thread in [self.relay_thread.take(), self.spectral_relay_thread.take()]
            .into_iter()
            .flatten()
        {
            let _ = thread.join();
        }
        self.shared.lock_runtime().close_wakeup_pipe();
        finished
    }
}

impl Drop for FerrousFfiBridge {
    fn drop(&mut self) {
        self.shutdown();
    }
}

/// Start the bridge thread and the threads that relay its output to the UI.
fn create_bridge() -> Result<FerrousFfiBridge, String> {
    connect_bridge(FrontendBridgeHandle::spawn()?)
}

/// Start the threads that relay the output of the bridge behind `handle`
/// to the UI.
fn connect_bridge(handle: FrontendBridgeHandle) -> Result<FerrousFfiBridge, String> {
    let import_gate = handle.import_gate();
    let parts = handle.into_parts();
    let (event_rx, spectral_rx) = (parts.events, parts.spectra);
    let (wake_read_fd, wake_write_fd) = create_nonblocking_pipe().unwrap_or((-1, -1));
    let shared = Arc::new(FfiShared::new(
        FfiRuntime::new(parts.commands, wake_read_fd, wake_write_fd),
        parts.spectral_generation,
        parts.spectrogram_stops,
    ));
    let _ = shared
        .lock_runtime()
        .command_tx
        .send(BridgeCommand::RequestSnapshot);

    // Dropping `bridge` on an error below stops everything started so far.
    let mut bridge = FerrousFfiBridge {
        shared: Arc::clone(&shared),
        import_gate,
        bridge_thread: Some(parts.thread),
        shutdown_timeout: BRIDGE_SHUTDOWN_TIMEOUT,
        relay_thread: None,
        spectral_relay_thread: None,
    };
    let relay_shared = Arc::clone(&shared);
    bridge.relay_thread = Some(
        thread::Builder::new()
            .name("ferrous-ffi-relay".to_string())
            .spawn(move || run_ffi_relay_loop(relay_shared, event_rx))
            .map_err(|error| format!("failed to start the bridge event relay: {error}"))?,
    );
    bridge.spectral_relay_thread = Some(
        thread::Builder::new()
            .name("ferrous-spectral-relay".to_string())
            .spawn(move || run_spectral_relay(&shared, &spectral_rx))
            .map_err(|error| format!("failed to start the spectrogram relay: {error}"))?,
    );
    Ok(bridge)
}

/// Run the body of the exported function `name`, returning `on_panic`'s
/// value for the panic's message if it panics. A panic must not unwind out
/// of an `extern "C"` function, which would abort the process.
fn ffi_call<R>(name: &str, on_panic: impl FnOnce(String) -> R, body: impl FnOnce() -> R) -> R {
    panic_guard::catch(name, || {
        #[cfg(test)]
        test_hooks::checkpoint(name);
        body()
    })
    .unwrap_or_else(on_panic)
}

/// Write `value` through `out` unless it is null.
///
/// # Safety
///
/// `out` must be null or valid for writing one `T`.
unsafe fn write_out<T: Copy>(out: *mut T, value: T) {
    if !out.is_null() {
        // SAFETY: The caller guarantees that a non-null `out` is writable.
        unsafe { *out = value };
    }
}

/// The `len` bytes at `ptr`, or `None` for a null or empty input.
///
/// # Safety
///
/// A non-null `ptr` must point to `len` readable bytes that stay unchanged
/// for `'a`.
unsafe fn input_bytes<'a>(ptr: *const c_uchar, len: usize) -> Option<&'a [u8]> {
    if ptr.is_null() || len == 0 {
        return None;
    }
    // SAFETY: The caller guarantees `len` readable bytes at the non-null `ptr`.
    Some(unsafe { std::slice::from_raw_parts(ptr, len) })
}

/// The bridge behind `handle`, or `None` for a null handle.
///
/// # Safety
///
/// `handle` must be null or a pointer returned by
/// [`ferrous_ffi_bridge_create`] that has not been destroyed, and it must
/// stay alive for `'a`.
unsafe fn bridge_ref<'a>(handle: *mut FerrousFfiBridge) -> Option<&'a FerrousFfiBridge> {
    // SAFETY: The caller guarantees that a non-null `handle` is a live bridge.
    unsafe { handle.as_ref() }
}

/// Hand `bytes` to the caller, who frees them with [`free_raw_buffer`]
/// through the matching exported free function.
///
/// # Safety
///
/// `len_out` must be null or writable for one `usize`.
unsafe fn into_raw_buffer(bytes: Vec<u8>, len_out: *mut usize) -> *mut c_uchar {
    let len = bytes.len();
    let ptr = Box::into_raw(bytes.into_boxed_slice()).cast::<c_uchar>();
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, len) };
    ptr
}

/// Free a buffer that [`into_raw_buffer`] handed out.
///
/// # Safety
///
/// `ptr` must be null, or `ptr` and `len` must be a pointer and length from
/// [`into_raw_buffer`] whose buffer has not been freed.
unsafe fn free_raw_buffer(ptr: *mut c_uchar, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    // SAFETY: The caller guarantees that `ptr` and `len` describe a boxed
    // slice that `into_raw_buffer` leaked and nothing has freed.
    drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)) });
}

/// Pop one buffer from the bridge's runtime with `pop` and hand it out.
///
/// # Safety
///
/// `handle` must be null or a live bridge, and `len_out` must be null or
/// writable for one `usize`.
unsafe fn pop_buffer(
    name: &str,
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
    pop: impl FnOnce(&FfiShared, &mut FfiRuntime) -> Option<Vec<u8>>,
) -> *mut c_uchar {
    // Zeroed before anything can panic, so a failed call reports no buffer.
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, 0) };
    ffi_call(
        name,
        |_| std::ptr::null_mut(),
        || {
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            let Some(bridge) = (unsafe { bridge_ref(handle) }) else {
                return std::ptr::null_mut();
            };
            let bytes = pop(&bridge.shared, &mut bridge.shared.lock_runtime());
            match bytes {
                // SAFETY: The caller guarantees that `len_out` is null or writable.
                Some(bytes) => unsafe { into_raw_buffer(bytes, len_out) },
                None => std::ptr::null_mut(),
            }
        },
    )
}

/// Run a tag editor request that answers with a JSON buffer. A panic in the
/// request answers with an error response, which the UI shows like any
/// failed request; invalid input answers with null.
///
/// # Safety
///
/// `len_out` must be null or writable for one `usize`.
unsafe fn tag_editor_call(
    name: &str,
    len_out: *mut usize,
    request: impl FnOnce() -> Option<Vec<u8>>,
) -> *mut c_uchar {
    // Zeroed before anything can panic, so a failed call reports no buffer.
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, 0) };
    ffi_call(
        name,
        |_| std::ptr::null_mut(),
        || {
            let response = panic_guard::catch(name, || {
                #[cfg(test)]
                test_hooks::checkpoint("tag_editor_request");
                request()
            })
            .unwrap_or_else(|message| Some(tag_editor::serialize_error_response(&message)));
            match response {
                // SAFETY: The caller guarantees that `len_out` is null or writable.
                Some(bytes) => unsafe { into_raw_buffer(bytes, len_out) },
                None => std::ptr::null_mut(),
            }
        },
    )
}

/// Three spectrogram levels for the pair plots' frequency legend, red first.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectral_prism(hz: f32) -> u32 {
    ffi_call(
        "ferrous_ffi_spectral_prism",
        |_| 0,
        || crate::analysis::prism_levels(hz),
    )
}

/// Shared retention policy used by the decoder and each Qt channel view.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_ring_capacity(
    width: u32,
    sample_rate: u32,
    hop: u32,
    bins: u32,
    channels: u32,
    zoom: f64,
    centered: bool,
) -> u64 {
    ffi_call(
        "ferrous_ffi_spectrogram_ring_capacity",
        |_| 0,
        || {
            crate::analysis::retention::SpectrogramBufferConfig {
                width,
                sample_rate,
                hop,
                bins,
                channels,
                zoom,
                centered,
            }
            .limits(crate::analysis::retention::lookahead_seconds())
            .capacity
        },
    )
}

/// The column hop of spectrogram data of audio at `sample_rate` at `zoom`.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_column_hop(sample_rate: u32, zoom: f32) -> u32 {
    ffi_call(
        "ferrous_ffi_spectrogram_column_hop",
        |_| 0,
        || {
            u32::try_from(crate::analysis::spectrogram_column_hop(sample_rate, zoom))
                .unwrap_or(u32::MAX)
        },
    )
}

/// The zoom Qt draws spectrogram data of audio at `sample_rate` whose
/// columns are `hop` samples apart at, when `zoom` was asked for: a column
/// a pixel unless the hop is the reference hop.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_render_zoom(
    sample_rate: u32,
    hop: u32,
    zoom: f64,
) -> f64 {
    ffi_call(
        "ferrous_ffi_spectrogram_render_zoom",
        |_| zoom,
        || {
            crate::analysis::spectrogram_render_zoom(
                sample_rate,
                usize::try_from(hop).unwrap_or(usize::MAX),
                zoom,
            )
        },
    )
}

/// The zoom Qt draws spectrogram data of audio at `sample_rate` whose
/// columns are `hop` samples apart at, at `render_zoom`: the render zoom
/// times the hop over the reference hop. The decoder reckons the centered
/// view's window with the same arithmetic.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_effective_zoom(
    sample_rate: u32,
    hop: u32,
    render_zoom: f64,
) -> f64 {
    ffi_call(
        "ferrous_ffi_spectrogram_effective_zoom",
        |_| render_zoom,
        || {
            crate::analysis::spectrogram_effective_zoom(
                sample_rate,
                usize::try_from(hop).unwrap_or(usize::MAX),
                render_zoom,
            )
        },
    )
}

/// The column after the last that a spectrogram session at `zoom`, with
/// `fft_size`-sample windows, decodes of a file of `frames` frames at
/// `sample_rate`: where the centered view of the file ends once the session
/// has decoded its end. The decoder places its centered views by it.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_decoded_end_column(
    frames: u64,
    fft_size: u32,
    zoom: f32,
    sample_rate: u32,
) -> u64 {
    ffi_call(
        "ferrous_ffi_spectrogram_decoded_end_column",
        |_| 0,
        || {
            crate::analysis::spectrogram_decoded_end_column(
                frames,
                usize::try_from(fft_size).unwrap_or(usize::MAX),
                zoom,
                sample_rate,
            )
        },
    )
}

/// The column hop of spectrogram data of audio at `sample_rate` at zoom
/// 1, which zoom levels are relative to.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_reference_hop(sample_rate: u32) -> u32 {
    ffi_call(
        "ferrous_ffi_spectrogram_reference_hop",
        |_| 1024,
        || {
            u32::try_from(crate::analysis::spectrogram_reference_hop(sample_rate))
                .unwrap_or(u32::MAX)
        },
    )
}

/// The zoom at which the columns a spectrogram session decodes of a file of
/// `frames` frames at `sample_rate`, with `fft_size`-sample windows, fill a
/// view `width` logical pixels wide; 1 when they fill it at zoom 1 or the
/// length is unknown (0). The default zoom of a track shorter than the view
/// when the user has such tracks stretched.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_fit_zoom(
    frames: u64,
    fft_size: u32,
    sample_rate: u32,
    width: u32,
) -> f32 {
    ffi_call(
        "ferrous_ffi_spectrogram_fit_zoom",
        |_| 1.0,
        || {
            crate::analysis::spectrogram_fit_zoom(
                frames,
                usize::try_from(fft_size).unwrap_or(usize::MAX),
                sample_rate,
                width,
            )
        },
    )
}

/// The zoom the spectrogram moves to when `requested` is asked of it at
/// `current`; `current` if it keeps its zoom.
#[no_mangle]
pub extern "C" fn ferrous_ffi_spectrogram_zoom_after_request(current: f32, requested: f32) -> f32 {
    ffi_call(
        "ferrous_ffi_spectrogram_zoom_after_request",
        |_| current,
        || crate::analysis::accepted_spectrogram_zoom(current, requested).unwrap_or(current),
    )
}

/// Start the bridge. Returns null if it cannot start, and writes why, in
/// UTF-8, to `error_buf`: as much of the reason as fits in `error_capacity`
/// bytes, cut at a character boundary, with its length in `error_len_out`
/// (0 when the bridge starts). The UI shows and logs the reason.
///
/// # Safety
///
/// `error_buf` must be null or writable for `error_capacity` bytes, and
/// `error_len_out` null or writable for one `usize`.
#[no_mangle]
pub unsafe extern "C" fn ferrous_ffi_bridge_create(
    error_buf: *mut c_uchar,
    error_capacity: usize,
    error_len_out: *mut usize,
) -> *mut FerrousFfiBridge {
    let started = ffi_call("ferrous_ffi_bridge_create", Err, create_bridge);
    let reason = started.as_ref().err().map_or("", String::as_str);
    // SAFETY: The caller guarantees that `error_buf` and `error_len_out`
    // are null or writable for as much as they are given for.
    unsafe { write_reason(reason, error_buf, error_capacity, error_len_out) };
    started.map_or(std::ptr::null_mut(), |bridge| {
        Box::into_raw(Box::new(bridge))
    })
}

/// Write as much of `reason` as fits in `capacity` bytes to `buf`, cut at a
/// character boundary, and the number of bytes written to `len_out`.
///
/// # Safety
///
/// `buf` must be null or writable for `capacity` bytes, and `len_out` null
/// or writable for one `usize`.
unsafe fn write_reason(reason: &str, buf: *mut c_uchar, capacity: usize, len_out: *mut usize) {
    let capacity = if buf.is_null() { 0 } else { capacity };
    let mut len = reason.len().min(capacity);
    while !reason.is_char_boundary(len) {
        len -= 1;
    }
    if len > 0 {
        // SAFETY: `buf` is not null, so the caller guarantees it is writable
        // for `capacity` bytes, which `len` does not exceed, and it cannot
        // overlap `reason`, which Rust owns.
        unsafe { std::ptr::copy_nonoverlapping(reason.as_ptr(), buf, len) };
    }
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, len) };
}

#[no_mangle]
/// Stop the bridge and free it. Blocks until the bridge has saved the
/// settings, the session, and Last.fm's queue, and stopped playback, or for
/// at most [`BRIDGE_SHUTDOWN_TIMEOUT`]. Returns false if one of them was not
/// saved, if an export timed out, if playback left a file open, or if
/// the bridge was still shutting down then, so they may be missing.
///
/// # Safety
///
/// `handle` must be null or a pointer previously returned by
/// [`ferrous_ffi_bridge_create`], and must not be used again after this call.
pub unsafe extern "C" fn ferrous_ffi_bridge_destroy(handle: *mut FerrousFfiBridge) -> bool {
    ffi_call(
        "ferrous_ffi_bridge_destroy",
        |_| false,
        || {
            if handle.is_null() {
                return true;
            }
            // SAFETY: The caller hands over the pointer `Box::into_raw`
            // made in `ferrous_ffi_bridge_create` and never uses it again.
            let mut bridge = unsafe { Box::from_raw(handle) };
            bridge.shutdown()
        },
    )
}

#[no_mangle]
/// Send a binary command to the bridge. Returns false if the command is
/// invalid or the bridge has stopped; the UI receives the reason as an event.
///
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// `cmd_ptr` must point to `cmd_len` readable bytes for the duration of this call.
pub unsafe extern "C" fn ferrous_ffi_bridge_send_binary(
    handle: *mut FerrousFfiBridge,
    cmd_ptr: *const c_uchar,
    cmd_len: usize,
) -> bool {
    ffi_call(
        "ferrous_ffi_bridge_send_binary",
        |_| false,
        || {
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            let Some(bridge) = (unsafe { bridge_ref(handle) }) else {
                return false;
            };
            // SAFETY: The caller guarantees `cmd_len` readable bytes at `cmd_ptr`.
            let Some(payload) = (unsafe { input_bytes(cmd_ptr, cmd_len) }) else {
                return false;
            };
            // Parse before locking, so the UI's queues stay free meanwhile.
            let parsed = parse_binary_command(payload);
            let mut runtime = bridge.shared.lock_runtime();
            #[cfg(test)]
            test_hooks::checkpoint("send_binary:locked");
            runtime.send_command(parsed)
        },
    )
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
pub unsafe extern "C" fn ferrous_ffi_bridge_wakeup_fd(handle: *mut FerrousFfiBridge) -> i32 {
    ffi_call(
        "ferrous_ffi_bridge_wakeup_fd",
        |_| -1,
        || {
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            unsafe { bridge_ref(handle) }
                .map_or(-1, |bridge| bridge.shared.lock_runtime().wake_read_fd)
        },
    )
}

#[no_mangle]
/// Writes how many times the analysis thread has turned the spectrogram
/// off, and the decode generation the latest time made, to `count_out` and
/// `generation_out`. A spectral chunk popped after that turn is stale unless
/// its generation is newer. Returns false, writing nothing, for a null
/// handle or pointer.
///
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`];
/// `count_out` and `generation_out` must be null or valid for a write.
pub unsafe extern "C" fn ferrous_ffi_bridge_spectrogram_stops(
    handle: *mut FerrousFfiBridge,
    count_out: *mut u64,
    generation_out: *mut u64,
) -> bool {
    ffi_call(
        "ferrous_ffi_bridge_spectrogram_stops",
        |_| false,
        || {
            if count_out.is_null() || generation_out.is_null() {
                return false;
            }
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            let Some(bridge) = (unsafe { bridge_ref(handle) }) else {
                return false;
            };
            let (count, generation) = bridge.shared.spectrogram_stops.load();
            // SAFETY: Both pointers are non-null, and the caller guarantees
            // that non-null ones are valid for a write.
            unsafe {
                count_out.write(count);
                generation_out.write(generation);
            }
            true
        },
    )
}

#[no_mangle]
/// Clear the wake descriptor's readiness once the UI has drained the
/// queues. It becomes ready again at once if anything is still queued, so
/// acknowledging before draining wakes the UI a second time for nothing.
///
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
pub unsafe extern "C" fn ferrous_ffi_bridge_ack_wakeup(handle: *mut FerrousFfiBridge) {
    ffi_call(
        "ferrous_ffi_bridge_ack_wakeup",
        |_| (),
        || {
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            if let Some(bridge) = unsafe { bridge_ref(handle) } {
                bridge.shared.lock_runtime().ack_wakeup();
            }
        },
    );
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// If `len_out` is non-null, it must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_bridge_pop_binary_event(
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
) -> *mut c_uchar {
    // SAFETY: The caller upholds `pop_buffer`'s contract, which is this one's.
    unsafe {
        pop_buffer(
            "ferrous_ffi_bridge_pop_binary_event",
            handle,
            len_out,
            |_, runtime| runtime.pop_binary_event(),
        )
    }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by
/// [`ferrous_ffi_bridge_pop_binary_event`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_bridge_free_binary_event(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_bridge_free_binary_event",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the pop function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// If `len_out` is non-null, it must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_bridge_pop_analysis_frame(
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
) -> *mut c_uchar {
    // SAFETY: The caller upholds `pop_buffer`'s contract, which is this one's.
    unsafe {
        pop_buffer(
            "ferrous_ffi_bridge_pop_analysis_frame",
            handle,
            len_out,
            |_, runtime| runtime.pop_analysis_frame(),
        )
    }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by
/// [`ferrous_ffi_bridge_pop_analysis_frame`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_bridge_free_analysis_frame(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_bridge_free_analysis_frame",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the pop function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// If `len_out` is non-null, it must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_bridge_pop_precomputed_spectrogram(
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
) -> *mut c_uchar {
    // SAFETY: The caller upholds `pop_buffer`'s contract, which is this one's.
    unsafe {
        pop_buffer(
            "ferrous_ffi_bridge_pop_precomputed_spectrogram",
            handle,
            len_out,
            |shared, runtime| {
                let frame = runtime.pop_precomputed_spectrogram()?;
                shared.spectral_space.notify_one();
                Some(frame)
            },
        )
    }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by
/// [`ferrous_ffi_bridge_pop_precomputed_spectrogram`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_bridge_free_precomputed_spectrogram(
    ptr: *mut c_uchar,
    len: usize,
) {
    ffi_call(
        "ferrous_ffi_bridge_free_precomputed_spectrogram",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the pop function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// If `len_out` or `version_out` are non-null, each must be writable for one value.
pub unsafe extern "C" fn ferrous_ffi_bridge_pop_library_tree(
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
    version_out: *mut u32,
) -> *mut c_uchar {
    // SAFETY: The caller guarantees that `version_out` is null or writable.
    unsafe { write_out(version_out, 0) };
    let pop = |_: &FfiShared, runtime: &mut FfiRuntime| {
        let frame = runtime.pop_library_tree_frame()?;
        // SAFETY: The caller guarantees that `version_out` is null or writable.
        unsafe { write_out(version_out, frame.version) };
        Some(frame.bytes)
    };
    // SAFETY: The caller upholds `pop_buffer`'s contract, which is part of this one.
    unsafe { pop_buffer("ferrous_ffi_bridge_pop_library_tree", handle, len_out, pop) }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by
/// [`ferrous_ffi_bridge_pop_library_tree`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_bridge_free_library_tree(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_bridge_free_library_tree",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the pop function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
/// If `len_out` or `seq_out` are non-null, each must be writable for one value.
pub unsafe extern "C" fn ferrous_ffi_bridge_pop_search_results(
    handle: *mut FerrousFfiBridge,
    len_out: *mut usize,
    seq_out: *mut u32,
) -> *mut c_uchar {
    // SAFETY: The caller guarantees that `seq_out` is null or writable.
    unsafe { write_out(seq_out, 0) };
    let pop = |_: &FfiShared, runtime: &mut FfiRuntime| {
        let frame = runtime.pop_search_results_frame()?;
        // SAFETY: The caller guarantees that `seq_out` is null or writable.
        unsafe { write_out(seq_out, frame.seq) };
        Some(frame.bytes)
    };
    // SAFETY: The caller upholds `pop_buffer`'s contract, which is part of this one.
    unsafe {
        pop_buffer(
            "ferrous_ffi_bridge_pop_search_results",
            handle,
            len_out,
            pop,
        )
    }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by
/// [`ferrous_ffi_bridge_pop_search_results`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_bridge_free_search_results(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_bridge_free_search_results",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the pop function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// Capture a search target on a worker. Returns null on failure. Free the
/// opaque UTF-8 token with [`ferrous_ffi_tag_editor_free_buffer`].
///
/// # Safety
///
/// `data` must point to `len` readable bytes during this call.
/// If non-null, `len_out` must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_artwork_revision(
    data: *const c_uchar,
    len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, 0) };
    ffi_call(
        "ferrous_ffi_artwork_revision",
        |_| None,
        || {
            // SAFETY: The caller guarantees `len` readable bytes at `data`.
            let path = std::str::from_utf8(unsafe { input_bytes(data, len) }?).ok()?;
            let token = crate::artwork::artwork_revision(&native_path(path)).ok()?;
            // SAFETY: The caller guarantees that `len_out` is null or writable.
            Some(unsafe { into_raw_buffer(token.into_bytes(), len_out) })
        },
    )
    .unwrap_or(std::ptr::null_mut())
}

#[no_mangle]
/// Read the tags of the files a JSON request names. A file that cannot be
/// read is reported in the response's failures.
///
/// # Safety
///
/// `paths_ptr` must point to `paths_len` readable bytes for the duration of this call.
/// If `len_out` is non-null it must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_tag_editor_load(
    paths_ptr: *const c_uchar,
    paths_len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees `paths_len` readable bytes at `paths_ptr`.
        let blob = unsafe { input_bytes(paths_ptr, paths_len) }?;
        let paths = tag_editor::parse_paths_blob(blob).ok()?;
        let response = tag_editor::load_rows_for_paths(&paths);
        tag_editor::serialize_load_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_tag_editor_load", len_out, request) }
}

#[no_mangle]
/// # Safety
///
/// `save_ptr` must point to `save_len` readable bytes for the duration of this call.
/// If `len_out` is non-null it must be writable for one `usize`.
pub unsafe extern "C" fn ferrous_ffi_tag_editor_save(
    save_ptr: *const c_uchar,
    save_len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees `save_len` readable bytes at `save_ptr`.
        let blob = unsafe { input_bytes(save_ptr, save_len) }?;
        let request = tag_editor::parse_save_request(blob).ok()?;
        let response = tag_editor::save_rows(request);
        tag_editor::serialize_save_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_tag_editor_save", len_out, request) }
}

#[no_mangle]
/// Rename files without retaining a bridge handle. The caller publishes successful pairs later.
///
/// # Safety
/// `data` must contain `len` readable bytes; `len_out` must be null or writable.
pub unsafe extern "C" fn ferrous_ffi_tag_editor_rename(
    data: *const c_uchar,
    len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees `len` readable bytes at `data`.
        let blob = unsafe { input_bytes(data, len) }?;
        let request = tag_editor::parse_rename_request(blob).ok()?;
        let response = tag_editor::rename_rows(request);
        tag_editor::serialize_rename_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_tag_editor_rename", len_out, request) }
}

#[no_mangle]
/// What renaming the files of a rename request would do, without renaming
/// any: the response of [`ferrous_ffi_tag_editor_rename`], with each row's
/// planned new path or why it would not be renamed.
///
/// # Safety
/// `data` must contain `len` readable bytes; `len_out` must be null or writable.
pub unsafe extern "C" fn ferrous_ffi_tag_editor_preview_rename(
    data: *const c_uchar,
    len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees `len` readable bytes at `data`.
        let blob = unsafe { input_bytes(data, len) }?;
        let request = tag_editor::parse_rename_request(blob).ok()?;
        let response = tag_editor::preview_rename_rows(&request);
        tag_editor::serialize_rename_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_tag_editor_preview_rename", len_out, request) }
}

/// A reference to the bridge's import gate that a tag editor worker can own.
///
/// File renames go through it so the bridge learns about them in order with
/// the import results that read the same files; see [`ImportGate`]. It stays
/// valid after the bridge is destroyed, when renames still happen on disk but
/// nothing is told about them.
pub struct FerrousFfiRenameGate {
    gate: Arc<ImportGate>,
}

#[no_mangle]
/// Take a reference to the bridge's import gate. It does not lock the gate,
/// so the UI thread may call it. Release it with
/// [`ferrous_ffi_rename_gate_free`].
///
/// # Safety
///
/// `handle` must be null or a valid pointer returned by [`ferrous_ffi_bridge_create`].
pub unsafe extern "C" fn ferrous_ffi_bridge_rename_gate(
    handle: *mut FerrousFfiBridge,
) -> *mut FerrousFfiRenameGate {
    ffi_call(
        "ferrous_ffi_bridge_rename_gate",
        |_| std::ptr::null_mut(),
        || {
            // SAFETY: The caller guarantees that a non-null `handle` is live.
            let Some(bridge) = (unsafe { bridge_ref(handle) }) else {
                return std::ptr::null_mut();
            };
            Box::into_raw(Box::new(FerrousFfiRenameGate {
                gate: Arc::clone(&bridge.import_gate),
            }))
        },
    )
}

#[no_mangle]
/// # Safety
///
/// `gate` must be null or a pointer returned by [`ferrous_ffi_bridge_rename_gate`]
/// that is not used again after this call.
pub unsafe extern "C" fn ferrous_ffi_rename_gate_free(gate: *mut FerrousFfiRenameGate) {
    ffi_call(
        "ferrous_ffi_rename_gate_free",
        |_| (),
        || {
            if !gate.is_null() {
                // SAFETY: The caller transfers ownership of a pointer from `Box::into_raw`.
                drop(unsafe { Box::from_raw(gate) });
            }
        },
    );
}

#[no_mangle]
/// Rename files like [`ferrous_ffi_tag_editor_rename`] and tell the bridge
/// about the successful renames as one change. It renames files on disk and
/// waits while another rename is in progress, so call it from a worker
/// thread, never from the UI thread.
///
/// # Safety
///
/// `gate` must be null or a valid pointer returned by [`ferrous_ffi_bridge_rename_gate`].
/// `data` must contain `len` readable bytes; `len_out` must be null or writable.
pub unsafe extern "C" fn ferrous_ffi_rename_gate_rename(
    gate: *const FerrousFfiRenameGate,
    data: *const c_uchar,
    len: usize,
    len_out: *mut usize,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees that a non-null `gate` is live.
        let gate = unsafe { gate.as_ref() }?;
        // SAFETY: The caller guarantees `len` readable bytes at `data`.
        let blob = unsafe { input_bytes(data, len) }?;
        let request = tag_editor::parse_rename_request(blob).ok()?;
        let response = rename_through_gate(&gate.gate, request);
        tag_editor::serialize_rename_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_rename_gate_rename", len_out, request) }
}

/// Rename files for the tag editor, and tell the bridge through `gate` which
/// files moved and what the rename read from them.
pub(super) fn rename_through_gate(
    gate: &ImportGate,
    request: tag_editor::RenameRequest,
) -> tag_editor::RenameResponse {
    // A panic in the rename still finishes it in the gate, so imports
    // waiting for it go on.
    gate.rename_with_details(|| {
        let (response, refresh) = tag_editor::rename_rows_with_refresh(request);
        let renames = renamed_paths(&response);
        let details = renamed_details(&renames, refresh);
        (response, renames, details)
    })
}

/// What the bridge needs to know about the files in `renames` at their new
/// paths, read here so that the bridge thread does no file or database I/O.
fn renamed_details(renames: &PathRenames, refresh: TrackRefresh) -> RenamedDetails {
    let TrackRefresh { indexed, problem } = refresh;
    let fingerprints = renames
        .values()
        .filter_map(|path| Some((path.clone(), track_file_fingerprint(path)?)))
        .collect();
    RenamedDetails {
        indexed,
        fingerprints,
        problem,
        ..RenamedDetails::default()
    }
}

/// The files `response` reports as moved to a new path.
fn renamed_paths(response: &tag_editor::RenameResponse) -> PathRenames {
    response
        .results
        .iter()
        .filter(|result| result.ok)
        .filter_map(|result| {
            let new_path = result.new_path.as_deref()?;
            (result.path != new_path).then(|| {
                (
                    native_path(&result.path).into_owned(),
                    native_path(new_path).into_owned(),
                )
            })
        })
        .collect()
}

/// How long the Properties dialog's read of the library waits for a scan's
/// write to the database to end.
const PROPERTIES_LIBRARY_TIMEOUT: Duration = Duration::from_secs(5);

#[no_mangle]
/// Read what the Properties dialog shows for a JSON request: the details
/// of one track, or a summary of a set of library items; see
/// [`properties::load`]. It reads files and the library's database, so call
/// it from a worker thread, never from the UI or bridge thread. Free the
/// response with [`ferrous_ffi_tag_editor_free_buffer`]. Returns null once
/// `cancelled` says the caller no longer waits for it, or if it fails.
///
/// # Safety
///
/// `data` must point to `len` readable bytes for the duration of this call.
/// If `len_out` is non-null it must be writable for one `usize`.
/// `cancelled` must be safe to call with `context` from this thread until
/// this call returns.
pub unsafe extern "C" fn ferrous_ffi_properties_load(
    data: *const c_uchar,
    len: usize,
    len_out: *mut usize,
    cancelled: unsafe extern "C" fn(*const std::ffi::c_void) -> bool,
    context: *const std::ffi::c_void,
) -> *mut c_uchar {
    let request = || {
        // SAFETY: The caller guarantees `len` readable bytes at `data`.
        let blob = unsafe { input_bytes(data, len) }?;
        let request = match properties::parse_request(blob) {
            Ok(request) => request,
            Err(error) => return Some(tag_editor::serialize_error_response(&error)),
        };
        let is_cancelled = || {
            // SAFETY: The caller guarantees the callback may be called with
            // `context` until this function returns.
            unsafe { cancelled(context) }
        };
        let open_library = || {
            crate::library::open_library_database(PROPERTIES_LIBRARY_TIMEOUT)
                .map_err(|error| format!("could not open the library: {error:#}"))
        };
        let response = properties::load(&request, open_library, &is_cancelled).ok()?;
        properties::serialize_response(&response).ok()
    };
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { tag_editor_call("ferrous_ffi_properties_load", len_out, request) }
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer previously returned by one of the
/// tag editor helpers, [`ferrous_ffi_properties_load`] or [`ferrous_ffi_artwork_revision`].
pub unsafe extern "C" fn ferrous_ffi_tag_editor_free_buffer(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_tag_editor_free_buffer",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer a tag editor function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// Decode one waveform viewport at display resolution, with cooperative
/// cancellation between decoder packets. Returns null if the file cannot be
/// decoded or the decode was cancelled.
///
/// # Safety
///
/// `path_ptr` must point to `path_len` readable UTF-8 bytes for this call.
/// If `len_out` is non-null it must be writable for one `usize`.
/// `cancelled` must be safe to call with `context` from this thread until
/// this call returns.
pub unsafe extern "C" fn ferrous_ffi_waveform_window_cancellable(
    path_ptr: *const c_uchar,
    path_len: usize,
    audio_track: u32,
    start_seconds: f64,
    end_seconds: f64,
    max_points: u32,
    len_out: *mut usize,
    cancelled: unsafe extern "C" fn(*const std::ffi::c_void) -> bool,
    context: *const std::ffi::c_void,
) -> *mut c_uchar {
    // Zeroed before anything can panic, so a failed call reports no buffer.
    // SAFETY: The caller guarantees that `len_out` is null or writable.
    unsafe { write_out(len_out, 0) };
    ffi_call(
        "ferrous_ffi_waveform_window_cancellable",
        |_| std::ptr::null_mut(),
        || {
            if max_points == 0 {
                return std::ptr::null_mut();
            }
            // SAFETY: The caller supplies a readable path for the duration of the call.
            let Some(bytes) = (unsafe { input_bytes(path_ptr, path_len) }) else {
                return std::ptr::null_mut();
            };
            let Ok(path) = std::str::from_utf8(bytes) else {
                return std::ptr::null_mut();
            };
            let is_cancelled = || {
                // SAFETY: The caller guarantees the callback may be called with
                // `context` until this function returns.
                unsafe { cancelled(context) }
            };
            let Ok(window) = crate::analysis::decode_waveform_window_cancellable(
                &native_path(path),
                audio_track,
                start_seconds,
                end_seconds,
                usize::try_from(max_points).unwrap_or(usize::MAX),
                &is_cancelled,
            ) else {
                return std::ptr::null_mut();
            };
            // SAFETY: The caller guarantees that `len_out` is null or writable.
            unsafe { into_raw_buffer(encode_waveform_window(&window), len_out) }
        },
    )
}

/// The waveform reader of a `kind` the UI passes: 0 for a waveform view,
/// 1 for the level meter.
fn waveform_reader(kind: u32) -> Option<crate::analysis::WaveformReader> {
    match kind {
        0 => Some(crate::analysis::WaveformReader::View),
        1 => Some(crate::analysis::WaveformReader::Meter),
        _ => None,
    }
}

/// Retain or release a waveform reader of `kind` for the file at the path
/// of `path_len` bytes at `path_ptr`.
///
/// # Safety
///
/// `path_ptr` must point to `path_len` readable bytes for this call.
unsafe fn change_waveform_reader(
    name: &str,
    path_ptr: *const c_uchar,
    path_len: usize,
    kind: u32,
    change: fn(&std::path::Path, crate::analysis::WaveformReader),
) {
    ffi_call(
        name,
        |_| (),
        || {
            // SAFETY: The caller supplies a readable path for the duration of the call.
            let Some(bytes) = (unsafe { input_bytes(path_ptr, path_len) }) else {
                return;
            };
            let (Ok(path), Some(reader)) = (std::str::from_utf8(bytes), waveform_reader(kind))
            else {
                return;
            };
            change(&native_path(path), reader);
        },
    );
}

#[no_mangle]
/// A waveform reader of `kind` (0 a view, 1 the level meter) starts reading
/// the file at the path, which [`ferrous_ffi_waveform_window_cancellable`]
/// then reads for it. The waveform detail service keeps what such readers
/// need of the file until each has released it. Cheap enough for the UI
/// thread.
///
/// # Safety
///
/// `path_ptr` must point to `path_len` readable UTF-8 bytes for this call.
pub unsafe extern "C" fn ferrous_ffi_waveform_reader_retain(
    path_ptr: *const c_uchar,
    path_len: usize,
    kind: u32,
) {
    // SAFETY: The caller supplies a readable path for the duration of the call.
    unsafe {
        change_waveform_reader(
            "ferrous_ffi_waveform_reader_retain",
            path_ptr,
            path_len,
            kind,
            crate::analysis::retain_reader,
        );
    };
}

#[no_mangle]
/// A waveform reader that [`ferrous_ffi_waveform_reader_retain`] retained
/// stops reading the file. Cheap enough for the UI thread: call
/// [`ferrous_ffi_waveform_release_unread`] after it, off that thread.
///
/// # Safety
///
/// `path_ptr` must point to `path_len` readable UTF-8 bytes for this call.
pub unsafe extern "C" fn ferrous_ffi_waveform_reader_release(
    path_ptr: *const c_uchar,
    path_len: usize,
    kind: u32,
) {
    // SAFETY: The caller supplies a readable path for the duration of the call.
    unsafe {
        change_waveform_reader(
            "ferrous_ffi_waveform_reader_release",
            path_ptr,
            path_len,
            kind,
            crate::analysis::release_reader,
        );
    };
}

#[no_mangle]
/// Free what the waveform detail service holds that no reader needs any
/// more. It may close a decoder, which can take a while, so it is called
/// off the UI thread.
pub extern "C" fn ferrous_ffi_waveform_release_unread() {
    ffi_call(
        "ferrous_ffi_waveform_release_unread",
        |_| (),
        crate::analysis::release_unread,
    );
}

#[no_mangle]
/// # Safety
///
/// `ptr` and `len` must describe a buffer returned by
/// [`ferrous_ffi_waveform_window_cancellable`] and not yet freed.
pub unsafe extern "C" fn ferrous_ffi_waveform_window_free(ptr: *mut c_uchar, len: usize) {
    ffi_call(
        "ferrous_ffi_waveform_window_free",
        |_| (),
        || {
            // SAFETY: The caller passes a buffer the waveform function handed out.
            unsafe { free_raw_buffer(ptr, len) };
        },
    );
}

#[no_mangle]
/// # Safety
///
/// Each `(ptr, len)` pair must point to `len` readable bytes for the
/// duration of this call (or `ptr` may be null when `len` is 0).
pub unsafe extern "C" fn ferrous_ffi_fuzzy_match_score(
    candidate_album_ptr: *const c_uchar,
    candidate_album_len: usize,
    candidate_artist_ptr: *const c_uchar,
    candidate_artist_len: usize,
    wanted_album_ptr: *const c_uchar,
    wanted_album_len: usize,
    wanted_artist_ptr: *const c_uchar,
    wanted_artist_len: usize,
) -> f64 {
    ffi_call(
        "ferrous_ffi_fuzzy_match_score",
        |_| 0.0,
        || {
            let to_str = |ptr: *const c_uchar, len: usize| -> &str {
                // SAFETY: The caller guarantees `len` readable bytes at each
                // non-null `ptr` for the duration of this call.
                unsafe { input_bytes(ptr, len) }
                    .and_then(|bytes| std::str::from_utf8(bytes).ok())
                    .unwrap_or("")
            };
            crate::fuzzy_match::itunes_relevance_score(
                to_str(candidate_album_ptr, candidate_album_len),
                to_str(candidate_artist_ptr, candidate_artist_len),
                to_str(wanted_album_ptr, wanted_album_len),
                to_str(wanted_artist_ptr, wanted_artist_len),
            )
        },
    )
}

fn encode_waveform_window(window: &crate::analysis::WaveformWindow) -> Vec<u8> {
    const HEADER_BYTES: usize = 36;
    let values = window
        .extrema
        .len()
        .saturating_add(window.downmix_extrema.len());
    let mut bytes = Vec::with_capacity(HEADER_BYTES.saturating_add(values.saturating_mul(4)));
    // WVF2 appends point_count mono min/max pairs after native channel extrema.
    bytes.extend_from_slice(b"WVF2");
    bytes.extend_from_slice(&window.sample_rate_hz.to_le_bytes());
    bytes.extend_from_slice(&window.channel_count.to_le_bytes());
    bytes.extend_from_slice(&0_u16.to_le_bytes());
    bytes.extend_from_slice(&window.start_seconds.to_le_bytes());
    bytes.extend_from_slice(&window.end_seconds.to_le_bytes());
    bytes.extend_from_slice(&window.frames_per_point.to_le_bytes());
    let values_per_channel = if window.channel_count == 0 {
        0
    } else {
        window.extrema.len() / (usize::from(window.channel_count) * 2)
    };
    bytes.extend_from_slice(
        &u32::try_from(values_per_channel)
            .unwrap_or(u32::MAX)
            .to_le_bytes(),
    );
    for value in window.extrema.iter().chain(&window.downmix_extrema) {
        bytes.extend_from_slice(&value.to_le_bytes());
    }
    bytes
}

pub(super) fn parse_binary_command(payload: &[u8]) -> Result<Option<BridgeCommand>, String> {
    let Some((header, actual_payload)) = payload.split_at_checked(COMMAND_HEADER_BYTES) else {
        return Err("binary command payload too short".to_string());
    };
    let cmd_id = u16::from_le_bytes([header[0], header[1]]);
    let declared_len = usize_from_u32(u32::from_le_bytes([
        header[2], header[3], header[4], header[5],
    ]));
    if declared_len > MAX_COMMAND_PAYLOAD_BYTES || actual_payload.len() > MAX_COMMAND_PAYLOAD_BYTES
    {
        return Err(format!(
            "Command too large for the backend ({} bytes; the limit is {} MiB). Nothing was changed.",
            declared_len.max(actual_payload.len()),
            MAX_COMMAND_PAYLOAD_BYTES / (1024 * 1024)
        ));
    }
    if actual_payload.len() != declared_len {
        return Err(format!(
            "binary command payload length mismatch: header={declared_len}, actual={}",
            actual_payload.len()
        ));
    }

    let mut reader = BinaryReader::new(actual_payload);
    let command = if let Some(command) = parse_playback_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_queue_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_library_collection_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_library_ui_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_settings_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_analysis_command(cmd_id, &mut reader)? {
        command
    } else if let Some(command) = parse_system_command(cmd_id, &mut reader)? {
        command
    } else {
        return Err(format!("unknown binary command id {cmd_id}"));
    };

    Ok(Some(command))
}

fn parse_channel_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<BridgePlaybackCommand, String> {
    use crate::playback::{ChannelLevelChange, ChannelPanChange, MoggChannelMode};
    let track_token = reader.read_u64()?;
    if track_token == 0 {
        return Err("missing channel control track token".into());
    }
    if cmd_id == 101 {
        let mode = match reader.read_u8()? {
            0 => MoggChannelMode::Independent,
            1 => MoggChannelMode::Automatic,
            _ => return Err("invalid MOGG channel mode".into()),
        };
        return Ok(BridgePlaybackCommand::SetMoggMode { track_token, mode });
    }
    let adjustment = if matches!(cmd_id, 99 | 102) {
        let channel = reader.read_u8()?;
        if channel >= 64 {
            return Err("invalid channel index".into());
        }
        Some((channel, reader.read_u8()?))
    } else {
        None
    };
    if matches!(cmd_id, 102 | 103) {
        let adjustment = adjustment.map(|(channel, pan)| (channel, pan.cast_signed()));
        if adjustment.is_some_and(|(_, pan)| !(-100..=100).contains(&pan)) {
            return Err("invalid channel pan".into());
        }
        Ok(BridgePlaybackCommand::ChannelPans(ChannelPanChange {
            track_token,
            adjustment,
        }))
    } else {
        if adjustment.is_some_and(|(_, level)| level > crate::playback::CHANNEL_SILENCE) {
            return Err("invalid channel level".into());
        }
        Ok(BridgePlaybackCommand::ChannelLevels(ChannelLevelChange {
            track_token,
            adjustment,
        }))
    }
}

fn parse_playback_marker(reader: &mut BinaryReader<'_>) -> Result<BridgePlaybackCommand, String> {
    let track_token = reader.read_u64()?;
    if track_token == 0 {
        return Err("missing playback marker track".into());
    }
    let position = if reader.remaining() == 0 {
        None
    } else {
        let at = Duration::try_from_secs_f64(reader.read_f64()?)
            .map_err(|_| "invalid playback marker")?;
        if at.as_secs() > u64::from(u32::MAX) {
            return Err("playback marker out of range".into());
        }
        Some(at)
    };
    Ok(BridgePlaybackCommand::SetPlaybackMarker {
        track_token,
        position,
    })
}

fn parse_playback_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        1 => BridgeCommand::Playback(BridgePlaybackCommand::Play),
        2 => BridgeCommand::Playback(BridgePlaybackCommand::Pause),
        3 => BridgeCommand::Playback(BridgePlaybackCommand::Stop),
        4 => BridgeCommand::Playback(BridgePlaybackCommand::Next),
        5 => BridgeCommand::Playback(BridgePlaybackCommand::Previous),
        6 => {
            let value = reader.read_f64()?;
            if !value.is_finite() {
                return Err("set_volume value must be finite".to_string());
            }
            BridgeCommand::Playback(BridgePlaybackCommand::SetVolume(parse_f32(value)?))
        }
        104 => BridgeCommand::Playback(parse_playback_marker(reader)?),
        105 => BridgeCommand::Playback(BridgePlaybackCommand::TogglePlayPause),
        99..=103 => BridgeCommand::Playback(parse_channel_command(cmd_id, reader)?),
        96..=98 => {
            use crate::playback::ScrubCommand;
            let id = reader.read_u64()?;
            if id == 0 {
                return Err("missing scrub id".into());
            }
            let rate = if cmd_id == 98 {
                0.0
            } else {
                reader.read_f64()?
            };
            if !(-1.0..=1.0).contains(&rate) {
                return Err("invalid scrub rate".into());
            }
            let command = match cmd_id {
                96 => {
                    let track_token = reader.read_u64()?;
                    let origin = Duration::try_from_secs_f64(reader.read_f64()?)
                        .map_err(|_| "invalid scrub position")?;
                    if track_token == 0 || origin.as_secs() > u64::from(u32::MAX) {
                        return Err("invalid scrub origin".into());
                    }
                    ScrubCommand::Begin {
                        id,
                        track_token,
                        origin,
                        rate,
                    }
                }
                97 => ScrubCommand::Rate { id, rate },
                _ => ScrubCommand::End { id },
            };
            BridgeCommand::Playback(BridgePlaybackCommand::Scrub(command))
        }
        7 => {
            // Rejects negative, infinite and NaN values, and ones too large
            // for a `Duration`, which no track reaches.
            let position = Duration::try_from_secs_f64(reader.read_f64()?)
                .map_err(|_| "seek value must be finite, >= 0 and in range".to_string())?;
            BridgeCommand::Playback(BridgePlaybackCommand::Seek(position))
        }
        25 => {
            let mode = match reader.read_u8()? {
                1 => RepeatMode::One,
                2 => RepeatMode::All,
                _ => RepeatMode::Off,
            };
            BridgeCommand::Playback(BridgePlaybackCommand::SetRepeatMode(mode))
        }
        26 => BridgeCommand::Playback(BridgePlaybackCommand::SetShuffle(reader.read_u8()? != 0)),
        94 => BridgeCommand::Playback(BridgePlaybackCommand::SelectAudioTrack {
            track_token: reader.read_u64()?,
            number: reader.read_u32()?,
        }),
        89 => BridgeCommand::Playback(BridgePlaybackCommand::SetStopAfterCurrent {
            play_serial: reader.read_u64()?,
            enabled: match reader.read_u8()? {
                0 => false,
                1 => true,
                _ => return Err("invalid stop after current flag".to_string()),
            },
        }),
        53 => {
            let ch = reader.read_u8()?;
            BridgeCommand::Playback(BridgePlaybackCommand::ToggleChannelMute(ch))
        }
        54 => {
            let ch = reader.read_u8()?;
            BridgeCommand::Playback(BridgePlaybackCommand::SoloChannel(ch))
        }
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(command))
}

/// Queue commands. Those that name rows start with the u64 queue revision
/// the UI's rows showed, so the bridge can carry them across later edits.
fn parse_queue_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    if cmd_id == 12 {
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::Queue(BridgeQueueCommand::Clear)));
    }
    if cmd_id == 68 {
        // The u64 ID of the change to undo, from the queue undo section.
        let id = reader.read_u64()?;
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::Queue(BridgeQueueCommand::Undo(id))));
    }
    if cmd_id == 79 {
        // The u64 ID of the change to redo, from the queue undo section.
        let id = reader.read_u64()?;
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::Queue(BridgeQueueCommand::Redo(id))));
    }
    if cmd_id == 84 {
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::Queue(
            BridgeQueueCommand::ClearPlayNext,
        )));
    }
    if cmd_id == 90 {
        let revision = reader.read_u64()?;
        let path = PathBuf::from(reader.read_string()?);
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::SaveQueueAsPlaylist { revision, path }));
    }
    if cmd_id == 86 {
        // The u32 seq the results echo, then the query.
        let seq = reader.read_u32()?;
        let query = reader.read_string()?;
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::QueueSearch { seq, query }));
    }
    if !matches!(cmd_id, 8 | 9 | 10 | 11 | 63 | 70 | 83 | 85) {
        return Ok(None);
    }
    let revision = reader.read_u64()?;
    if cmd_id == 9 {
        // The u64 serial the snapshots echo, then the i32 row, -1 for none.
        let serial = reader.read_u64()?;
        let selected = match reader.read_i32()? {
            index if index < 0 => None,
            index => Some(usize_from_i32(index)?),
        };
        reader.expect_done()?;
        return Ok(Some(BridgeCommand::SelectQueueAt {
            revision,
            serial,
            selected,
        }));
    }
    let command = match cmd_id {
        8 => BridgeQueueCommand::PlayAt(usize_from_u32(reader.read_u32()?)),
        85 => BridgeQueueCommand::JumpTo(usize_from_u32(reader.read_u32()?)),
        63 => {
            let count = reader.read_count(4)?;
            let mut indices = Vec::with_capacity(count);
            for _ in 0..count {
                indices.push(usize_from_u32(reader.read_u32()?));
            }
            BridgeQueueCommand::RemoveMany(indices)
        }
        // A u32 count of u32 rows to mark to play next, or to unmark.
        83 => {
            let count = reader.read_count(4)?;
            let mut rows = Vec::with_capacity(count);
            for _ in 0..count {
                rows.push(usize_from_u32(reader.read_u32()?));
            }
            BridgeQueueCommand::TogglePlayNext(rows)
        }
        10 => BridgeQueueCommand::Remove(usize_from_u32(reader.read_u32()?)),
        // A u8 for where the rows go (0 before row `at`, 1 one row up, 2
        // one row down), the u32 row `at`, then the u32 rows.
        70 => {
            let how = reader.read_u8()?;
            let at = usize_from_u32(reader.read_u32()?);
            let to = match how {
                0 => RowsMove::Before(at),
                1 => RowsMove::Up,
                2 => RowsMove::Down,
                _ => return Err("unknown queue rows move".to_string()),
            };
            let count = reader.read_count(4)?;
            let mut rows = Vec::with_capacity(count);
            for _ in 0..count {
                rows.push(usize_from_u32(reader.read_u32()?));
            }
            BridgeQueueCommand::MoveRows { rows, to }
        }
        _ => {
            let from = usize_from_u32(reader.read_u32()?);
            let to = usize_from_u32(reader.read_u32()?);
            BridgeQueueCommand::Move { from, to }
        }
    };
    reader.expect_done()?;
    Ok(Some(BridgeCommand::QueueAt { revision, command }))
}

fn parse_library_collection_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        13 => BridgeLibraryCommand::AddTrack(into_path(reader.read_string()?)),
        14 => BridgeLibraryCommand::PlayTrack(into_path(reader.read_string()?)),
        15 => BridgeLibraryCommand::ReplaceWithAlbum(read_path_vec(reader)?),
        16 => BridgeLibraryCommand::AppendAlbum(read_path_vec(reader)?),
        17 => BridgeLibraryCommand::ReplaceAlbumByKey {
            artist: reader.read_string()?,
            album: reader.read_string()?,
        },
        18 => BridgeLibraryCommand::AppendAlbumByKey {
            artist: reader.read_string()?,
            album: reader.read_string()?,
        },
        19 => BridgeLibraryCommand::ReplaceArtistByKey {
            artist: reader.read_string()?,
        },
        20 => BridgeLibraryCommand::AppendArtistByKey {
            artist: reader.read_string()?,
        },
        37 => BridgeLibraryCommand::ReplaceAllTracks,
        38 => BridgeLibraryCommand::AppendAllTracks,
        48 => BridgeLibraryCommand::ReplaceRootByPath {
            root: reader.read_string()?,
        },
        49 => BridgeLibraryCommand::AppendRootByPath {
            root: reader.read_string()?,
        },
        46 => BridgeLibraryCommand::ApplyAlbumArt {
            track_path: into_path(reader.read_string()?),
            artwork_path: PathBuf::from(reader.read_string()?),
            artwork_revision: reader.read_string()?,
        },
        47 => BridgeLibraryCommand::RefreshEditedPaths(read_path_vec(reader)?),
        69 => read_queue_items(reader)?,
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(BridgeCommand::Library(command)))
}

fn parse_library_ui_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        21 => BridgeLibraryCommand::AddRoot {
            path: into_path(reader.read_string()?),
            name: reader.read_string()?,
        },
        22 => BridgeLibraryCommand::RemoveRoot(into_path(reader.read_string()?)),
        23 => BridgeLibraryCommand::RescanRoot(into_path(reader.read_string()?)),
        24 => BridgeLibraryCommand::RescanAll,
        35 => BridgeLibraryCommand::SetNodeExpanded {
            key: reader.read_string()?,
            expanded: reader.read_u8()? != 0,
        },
        60 => BridgeLibraryCommand::SetViewState {
            selection_key: reader.read_string()?,
            anchor_key: reader.read_string()?,
            anchor_offset: match reader.read_f32()? {
                value if value.is_finite() => value,
                _ => return Err("library view anchor offset must be finite".to_string()),
            },
        },
        61 => BridgeLibraryCommand::ShowTrackInLibrary(into_path(reader.read_string()?)),
        36 => BridgeLibraryCommand::SetSearchQuery {
            seq: reader.read_u32()?,
            query: reader.read_string()?,
            // The artists, albums and tracks to show, or none for the
            // default limits.
            limits: if reader.offset == reader.bytes.len() {
                [0; 3]
            } else {
                [reader.read_u32()?, reader.read_u32()?, reader.read_u32()?]
            },
        },
        45 => BridgeLibraryCommand::RenameRoot {
            path: into_path(reader.read_string()?),
            name: reader.read_string()?,
        },
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(BridgeCommand::Library(command)))
}

/// The payload of the command that sets the window layout: `has_geometry`
/// (u8), `x`, `y` (i32), `width`, `height` (u32), `maximized` (u8), the
/// sidebar and queue shares (f32, negative for the default),
/// `visualization_mode` (u8), `follow_current_track` (u8), and
/// `panes_locked` (u8). Values out
/// of range are dropped or brought in range, as when the settings are read.
fn read_window_layout(reader: &mut BinaryReader<'_>) -> Result<WindowLayout, String> {
    let has_geometry = reader.read_u8()? != 0;
    let (x, y) = (reader.read_i32()?, reader.read_i32()?);
    let (width, height) = (reader.read_u32()?, reader.read_u32()?);
    let maximized = reader.read_u8()? != 0;
    let ratio = |value: f32| {
        (value >= 0.0)
            .then_some(value)
            .and_then(window_layout::checked_ratio)
    };
    let sidebar_width_ratio = ratio(reader.read_f32()?);
    let queue_height_ratio = ratio(reader.read_f32()?);
    let visualization_mode = reader.read_u8()?.min(3);
    let follow_current_track = reader.read_u8()? != 0;
    let panes_locked = reader.read_u8()? != 0;
    Ok(WindowLayout {
        geometry: has_geometry
            .then(|| WindowGeometry::checked(x, y, width, height))
            .flatten(),
        maximized,
        sidebar_width_ratio,
        queue_height_ratio,
        visualization_mode,
        follow_current_track,
        panes_locked,
    })
}

/// The widths of the queue's Artist, Album and Length columns, each a u16
/// in logical pixels, 0 for the default. A width out of range is the
/// default, as when the settings are read.
fn read_queue_column_widths(reader: &mut BinaryReader<'_>) -> Result<QueueColumnWidths, String> {
    let mut width =
        || -> Result<Option<u16>, String> { Ok(queue_columns::checked_width(reader.read_u16()?)) };
    Ok(QueueColumnWidths {
        artist: width()?,
        album: width()?,
        length: width()?,
    })
}

/// The queue's column widths as [`read_queue_column_widths`] reads them.
fn push_queue_column_widths(out: &mut Vec<u8>, widths: &QueueColumnWidths) {
    for width in [widths.artist, widths.album, widths.length] {
        push_u16(out, width.unwrap_or(0));
    }
}

/// A u32 count of actions, each its id and its key sequences as strings,
/// as [`push_keyboard_shortcuts`] writes them. An entry the settings could
/// not keep, or more than they keep, is refused.
fn read_keyboard_shortcuts(reader: &mut BinaryReader<'_>) -> Result<KeyboardShortcuts, String> {
    // Two string lengths at least.
    let count = reader.read_count(8)?;
    if count > keyboard_shortcuts::MAX_ENTRIES {
        return Err("too many keyboard shortcuts".to_string());
    }
    let mut entries = Vec::with_capacity(count);
    for _ in 0..count {
        entries.push((reader.read_string()?, reader.read_string()?));
    }
    KeyboardShortcuts::from_entries(entries)
        .ok_or_else(|| "a keyboard shortcut is out of bounds".to_string())
}

/// Command 80: the keyboard shortcuts, then the u32 generation of the
/// request.
fn read_keyboard_shortcuts_command(
    reader: &mut BinaryReader<'_>,
) -> Result<BridgeSettingsCommand, String> {
    Ok(BridgeSettingsCommand::SetKeyboardShortcuts {
        shortcuts: read_keyboard_shortcuts(reader)?,
        generation: reader.read_u32()?,
    })
}

/// The keyboard shortcuts as command 80 lays them out, without the
/// generation.
fn push_keyboard_shortcuts(out: &mut Vec<u8>, shortcuts: &KeyboardShortcuts) {
    push_u32(out, clamp_u32(shortcuts.len()));
    for (id, sequences) in shortcuts.iter() {
        push_string(out, id);
        push_string(out, sequences);
    }
}

fn parse_settings_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        27 => match reader.read_f32()? {
            value if value.is_finite() => BridgeSettingsCommand::SetDbRange(value),
            _ => return Err("set_db_range value must be finite".to_string()),
        },
        28 => BridgeSettingsCommand::SetLogScale(reader.read_u8()? != 0),
        29 => BridgeSettingsCommand::SetShowFps(reader.read_u8()? != 0),
        65 => BridgeSettingsCommand::SetShowLevelMeter(reader.read_u8()? != 0),
        30 => {
            BridgeSettingsCommand::SetLibrarySortMode(LibrarySortMode::from_i32(reader.read_i32()?))
        }
        31 => BridgeSettingsCommand::SetFftSize(usize_from_u32(reader.read_u32()?)),
        32 => BridgeSettingsCommand::SetSpectrogramViewMode(SpectrogramViewMode::from_i32(
            i32::from(reader.read_u8()?),
        )),
        39 => BridgeSettingsCommand::SetSystemMediaControlsEnabled(reader.read_u8()? != 0),
        50 => BridgeSettingsCommand::SetSpectrogramDisplayMode(match reader.read_u8()? {
            1 => SpectrogramDisplayMode::Centered,
            _ => SpectrogramDisplayMode::Rolling,
        }),
        51 => BridgeSettingsCommand::SetShowSpectrogramCrosshair(reader.read_u8()? != 0),
        52 => BridgeSettingsCommand::SetShowSpectrogramScale(reader.read_u8()? != 0),
        55 => {
            let v = reader.read_u8()?.min(2);
            BridgeSettingsCommand::SetChannelButtonsVisibility(v)
        }
        56 => BridgeSettingsCommand::SetSpectrogramZoomEnabled(reader.read_u8()? != 0),
        40 => BridgeSettingsCommand::SetLastFmScrobblingEnabled(reader.read_u8()? != 0),
        41 => BridgeSettingsCommand::BeginLastFmAuth,
        42 => BridgeSettingsCommand::CompleteLastFmAuth,
        43 => BridgeSettingsCommand::DisconnectLastFm,
        44 => BridgeSettingsCommand::SetViewerFullscreenMode(ViewerFullscreenMode::from_i32(
            i32::from(reader.read_u8()?),
        )),
        59 => BridgeSettingsCommand::SetPreventDisplaySleepInFullscreen(reader.read_u8()? != 0),
        67 => BridgeSettingsCommand::SetLibraryWatchEnabled(reader.read_u8()? != 0),
        71 => BridgeSettingsCommand::SetWindowLayout(read_window_layout(reader)?),
        // The widths, then the u32 generation of the request.
        72 => BridgeSettingsCommand::SetQueueColumnWidths {
            widths: read_queue_column_widths(reader)?,
            generation: reader.read_u32()?,
        },
        73 => BridgeSettingsCommand::SetSpectrogramFrequencyCap(reader.read_u8()? != 0),
        74 => BridgeSettingsCommand::SetLastFmScrobblingPaused(reader.read_u8()? != 0),
        75 => BridgeSettingsCommand::SetLastFmShowScrobbleProgress(reader.read_u8()? != 0),
        76 => BridgeSettingsCommand::SetShowFullscreenTitleStrip(reader.read_u8()? != 0),
        77 => BridgeSettingsCommand::SetStretchShortTracks(reader.read_u8()? != 0),
        80 => read_keyboard_shortcuts_command(reader)?,
        81 => BridgeSettingsCommand::SetReplayGain(read_replay_gain_settings(reader)?),
        82 => BridgeSettingsCommand::SetShowReplayGainInStatusBar(reader.read_u8()? != 0),
        87 => BridgeSettingsCommand::SetLastFmNowPlayingShortTracks(reader.read_u8()? != 0),
        88 => BridgeSettingsCommand::SetLastFmSendScrobblesAtPlayEnd(reader.read_u8()? != 0),
        91 => {
            let id = reader.read_string()?;
            let name = reader.read_string()?;
            let device = if id.is_empty() && name.is_empty() {
                None
            } else {
                Some(AudioDevice::new(id, name).ok_or("invalid audio output")?)
            };
            let pause_on_disconnect = match reader.read_u8()? {
                0 => false,
                1 => true,
                _ => return Err("invalid disconnect policy".into()),
            };
            BridgeSettingsCommand::SetAudioOutput(AudioOutput {
                device,
                pause_on_disconnect,
            })
        }
        95 => BridgeSettingsCommand::SetIncludeVideos(reader.read_u8()? != 0),
        93 => BridgeSettingsCommand::SetShowFrequencyLegend(reader.read_u8()? != 0),
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(BridgeCommand::Settings(command)))
}

fn parse_analysis_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        92 => {
            let [mode, first, second, reserved] = reader.read_u32()?.to_le_bytes();
            let pair = match (mode, first, second, reserved) {
                (0, 0, 0, 0) => None,
                (2 | 3, a, b, 0) if a != b => Some(crate::analysis::SpectralPair {
                    phase: mode == 3,
                    first,
                    second,
                }),
                _ => return Err("invalid spectral plot or channel pair".to_owned()),
            };
            BridgeAnalysisCommand::SetSpectralPlot(pair)
        }
        57 => {
            let level = reader.read_f32()?;
            if !level.is_finite() || level <= 0.0 {
                return Err("zoom level must be finite and positive".to_string());
            }
            BridgeAnalysisCommand::SetSpectrogramZoomLevel(level)
        }
        58 => BridgeAnalysisCommand::SetSpectrogramWidgetWidth(reader.read_u32()?),
        64 => BridgeAnalysisCommand::SetSpectrogramActive(reader.read_u8()? != 0),
        // The u64 track token, a u8 that is 1 for a view the user moved away
        // from the playhead and 0 for one that follows it, and the f64
        // seconds the moved view is centred on (ignored when it follows).
        78 => {
            let track_token = reader.read_u64()?;
            let anchored = reader.read_u8()?;
            let seconds = reader.read_f64()?;
            let center_seconds = match anchored {
                0 => None,
                1 if seconds.is_finite() && seconds >= 0.0 => Some(seconds),
                1 => return Err("a view anchor must be finite and >= 0".to_string()),
                _ => return Err("unknown view anchor kind".to_string()),
            };
            BridgeAnalysisCommand::SetSpectrogramViewAnchor {
                track_token,
                center_seconds,
            }
        }
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(BridgeCommand::Analysis(command)))
}

fn parse_system_command(
    cmd_id: u16,
    reader: &mut BinaryReader<'_>,
) -> Result<Option<BridgeCommand>, String> {
    let command = match cmd_id {
        33 => BridgeCommand::RequestSnapshot,
        34 => BridgeCommand::Shutdown,
        66 => BridgeCommand::SaveState(reader.read_u32()?),
        _ => return Ok(None),
    };
    reader.expect_done()?;
    Ok(Some(command))
}

/// Library rows to queue: a u8 placement (0 append, 1 replace and play, 2
/// insert, 3 append and mark to play next), the u64 queue revision and u32 row an insertion goes before,
/// and a u32 count of rows, each a u8 kind and its value: 0 a list of
/// paths, 1 an artist's tree key or name, 2 a library root's path, 3 an
/// album's artist and album, each a tree key or name.
fn read_queue_items(reader: &mut BinaryReader<'_>) -> Result<BridgeLibraryCommand, String> {
    let placement = reader.read_u8()?;
    let revision = reader.read_u64()?;
    let at = usize_from_u32(reader.read_u32()?);
    let placement = match placement {
        0 => QueuePlacement::Append,
        1 => QueuePlacement::Replace,
        2 => QueuePlacement::Insert { revision, at },
        3 => QueuePlacement::PlayNext,
        _ => return Err("unknown queue placement".to_string()),
    };
    // A row is at least its kind and a u32 length or count.
    let count = reader.read_count(5)?;
    let mut items = Vec::with_capacity(count);
    for _ in 0..count {
        items.push(match reader.read_u8()? {
            0 => LibraryQueueItem::Paths(read_path_vec(reader)?),
            1 => LibraryQueueItem::Artist(reader.read_string()?),
            2 => LibraryQueueItem::Root(reader.read_string()?),
            3 => LibraryQueueItem::Album {
                artist: reader.read_string()?,
                album: reader.read_string()?,
            },
            _ => return Err("unknown library queue row".to_string()),
        });
    }
    Ok(BridgeLibraryCommand::QueueItems { items, placement })
}

fn read_path_vec(reader: &mut BinaryReader<'_>) -> Result<Vec<PathBuf>, String> {
    Ok(reader
        .read_string_vec()?
        .into_iter()
        .map(into_path)
        .collect())
}

struct BinaryReader<'a> {
    bytes: &'a [u8],
    offset: usize,
}

impl<'a> BinaryReader<'a> {
    fn new(bytes: &'a [u8]) -> Self {
        Self { bytes, offset: 0 }
    }

    fn expect_done(&self) -> Result<(), String> {
        if self.offset == self.bytes.len() {
            Ok(())
        } else {
            Err("binary command payload has trailing bytes".to_string())
        }
    }

    fn read_exact<const N: usize>(&mut self) -> Result<[u8; N], String> {
        if N > self.remaining() {
            return Err("binary command payload truncated".to_string());
        }
        let mut out = [0u8; N];
        out.copy_from_slice(&self.bytes[self.offset..self.offset + N]);
        self.offset += N;
        Ok(out)
    }

    fn read_u8(&mut self) -> Result<u8, String> {
        Ok(self.read_exact::<1>()?[0])
    }

    fn read_u16(&mut self) -> Result<u16, String> {
        Ok(u16::from_le_bytes(self.read_exact::<2>()?))
    }

    fn read_u32(&mut self) -> Result<u32, String> {
        Ok(u32::from_le_bytes(self.read_exact::<4>()?))
    }

    fn read_i32(&mut self) -> Result<i32, String> {
        Ok(i32::from_le_bytes(self.read_exact::<4>()?))
    }

    fn read_u64(&mut self) -> Result<u64, String> {
        Ok(u64::from_le_bytes(self.read_exact::<8>()?))
    }

    fn read_f32(&mut self) -> Result<f32, String> {
        Ok(f32::from_le_bytes(self.read_exact::<4>()?))
    }

    fn read_f64(&mut self) -> Result<f64, String> {
        Ok(f64::from_le_bytes(self.read_exact::<8>()?))
    }

    fn remaining(&self) -> usize {
        self.bytes.len() - self.offset
    }

    /// Read a u32 count of items that each take at least `min_item_bytes`,
    /// refusing one the rest of the payload cannot hold before anything is
    /// allocated for it.
    fn read_count(&mut self, min_item_bytes: usize) -> Result<usize, String> {
        let count = usize_from_u32(self.read_u32()?);
        if count > self.remaining() / min_item_bytes {
            return Err("binary command list count exceeds its payload".to_string());
        }
        Ok(count)
    }

    fn read_string(&mut self) -> Result<String, String> {
        let len = usize_from_u32(self.read_u32()?);
        if len > self.remaining() {
            return Err("binary command string truncated".to_string());
        }
        let bytes = &self.bytes[self.offset..self.offset + len];
        self.offset += len;
        Ok(String::from_utf8_lossy(bytes).into_owned())
    }

    fn read_string_vec(&mut self) -> Result<Vec<String>, String> {
        let count = self.read_count(4)?;
        let mut out = Vec::with_capacity(count);
        for _ in 0..count {
            out.push(self.read_string()?);
        }
        Ok(out)
    }
}

#[cfg(test)]
#[cfg(test)]
fn encode_binary_snapshot(snapshot: &BridgeSnapshot, queue_section: Option<Vec<u8>>) -> Vec<u8> {
    encode_packet(&snapshot_sections(snapshot, queue_section, None))
}

fn snapshot_sections(
    snapshot: &BridgeSnapshot,
    queue_section: Option<Vec<u8>>,
    play_next_section: Option<Vec<u8>>,
) -> SnapshotSections {
    let mut sections: SnapshotSections = vec![
        (SECTION_PLAYBACK, encode_playback_section(snapshot)),
        (SECTION_LIBRARY_META, encode_library_meta_section(snapshot)),
        (SECTION_METADATA, encode_metadata_section(snapshot)),
        (SECTION_SETTINGS, encode_settings_section(snapshot)),
        (SECTION_LASTFM, encode_lastfm_section(snapshot)),
        (
            SECTION_QUEUE_UNDO,
            encode_queue_undo_section(&snapshot.queue_undo),
        ),
    ];
    if let Some(section) = queue_section {
        sections.insert(1, (SECTION_QUEUE, section));
    }
    if let Some(section) = play_next_section {
        sections.push((SECTION_PLAY_NEXT, section));
    }
    sections
}

fn encode_playlist_saved_event(result: &Result<(), super::PlaylistSaveError>) -> Vec<u8> {
    let payload = match result {
        Ok(()) => vec![0],
        Err(super::PlaylistSaveError::QueueChanged) => vec![1],
        Err(super::PlaylistSaveError::Write(detail)) => {
            let mut bytes = vec![2];
            push_string(&mut bytes, detail);
            bytes
        }
    };
    encode_packet(&[(SECTION_PLAYLIST_SAVED, payload)])
}

/// The rows a Find in Queue query found: its seq, the queue revision, the
/// best row (`u32::MAX` for none), then the rows. `decodeQueueSearchSection`
/// in `ui/src/BinaryBridgeCodec.cpp` reads it.
fn encode_queue_search_event(frame: &QueueSearchFrame) -> Vec<u8> {
    let mut payload = Vec::with_capacity(20 + 4 * frame.rows.len());
    push_u32(&mut payload, frame.seq);
    push_u64(&mut payload, frame.revision);
    push_u32(&mut payload, frame.best.unwrap_or(u32::MAX));
    push_u32(&mut payload, clamp_u32(frame.rows.len()));
    for row in &frame.rows {
        push_u32(&mut payload, *row);
    }
    encode_packet(&[(SECTION_QUEUE_SEARCH, payload)])
}

/// The play-next section; `decodePlayNextSection` in
/// `ui/src/BinaryBridgeCodec.cpp` reads it.
fn encode_play_next_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let rows = &snapshot.playback.play_next;
    let mut out = Vec::with_capacity(12 + 4 * rows.len());
    push_u64(&mut out, snapshot.queue_revision);
    push_u32(&mut out, clamp_u32(rows.len()));
    for row in rows.iter() {
        push_u32(&mut out, clamp_u32(*row));
    }
    out
}

/// The queue undo section: the ID and kind of the step to undo, those of the
/// step to redo, the restored rows' change ID and revision, and their ranges.
/// `decodeQueueUndoSection` in `ui/src/BinaryBridgeCodec.cpp` reads it.
fn encode_queue_undo_section(undo: &QueueUndoState) -> Vec<u8> {
    let ranges = undo
        .restored
        .as_ref()
        .map_or(&[][..], |restored| restored.ranges.as_slice());
    let mut out = Vec::with_capacity(38 + 8 * ranges.len());
    push_u64(&mut out, undo.offer_id);
    push_u8(&mut out, undo.kind.map_or(0, |kind| kind as u8));
    push_u64(&mut out, undo.redo_id);
    push_u8(&mut out, undo.redo_kind.map_or(0, |kind| kind as u8));
    push_u64(
        &mut out,
        undo.restored.as_ref().map_or(0, |restored| restored.id),
    );
    push_u64(
        &mut out,
        undo.restored
            .as_ref()
            .map_or(0, |restored| restored.revision),
    );
    push_u32(&mut out, clamp_u32(ranges.len()));
    for (start, count) in ranges {
        push_u32(&mut out, clamp_u32(*start));
        push_u32(&mut out, clamp_u32(*count));
    }
    out
}

/// An error for the user: its category, its severity, then the subject,
/// the message and the system's text, and a u8, 1 if the subject is a track
/// that failed to play. `BinaryBridgeCodec`'s `SectionError` reads it.
fn encode_error_section(error: &BridgeError) -> Vec<u8> {
    let mut payload =
        Vec::with_capacity(15 + error.subject.len() + error.message.len() + error.detail.len());
    push_u8(&mut payload, error.category as u8);
    push_u8(&mut payload, error.severity as u8);
    push_string(&mut payload, &error.subject);
    push_string(&mut payload, &error.message);
    push_string(&mut payload, &error.detail);
    push_u8(&mut payload, u8::from(error.failed_to_play));
    // Only coded errors have this final field. Keep the diagnostic intact
    // for the log, independently of the language in which Qt displays it.
    if let Some(text) = &error.text {
        push_string(
            &mut payload,
            &serde_json::to_string(text).expect("serializable error arguments"),
        );
    }
    payload
}

fn encode_error_event(error: &BridgeError) -> Vec<u8> {
    encode_packet(&[(SECTION_ERROR, encode_error_section(error))])
}

/// The error that stands for `count` errors the UI did not take in time.
/// They may be of any category, so it is the system's.
fn encode_earlier_errors_event(count: usize) -> Vec<u8> {
    encode_error_event(&BridgeError::warning(
        ErrorCategory::System,
        if count == 1 {
            "1 earlier error was not shown.".to_string()
        } else {
            format!("{count} earlier errors were not shown.")
        },
    ))
}

/// The answer to a save before quitting: the request ID, whether it
/// saved, then what it could not save as bits, a u8 count of the reasons,
/// each its cause and its folder (empty for none), and the system's text;
/// zero, no reasons and empty for a save that succeeded.
/// `BinaryBridgeCodec`'s `SectionStateSaved` reads it.
fn encode_state_saved_event(request_id: u32, result: &Result<(), QuitSaveFailure>) -> Vec<u8> {
    let mut payload = Vec::new();
    push_u32(&mut payload, request_id);
    push_u8(&mut payload, u8::from(result.is_ok()));
    let failure = result.as_ref().err();
    push_u8(&mut payload, failure.map_or(0, QuitSaveFailure::subjects));
    let reasons = failure.map_or(&[][..], |failure| {
        &failure.reasons[..failure.reasons.len().min(QUIT_SAVE_REASONS_MAX)]
    });
    // At most QUIT_SAVE_REASONS_MAX, which is far below u8::MAX.
    push_u8(&mut payload, u8::try_from(reasons.len()).unwrap_or(u8::MAX));
    for reason in reasons {
        push_u8(&mut payload, reason.cause as u8);
        push_string(
            &mut payload,
            &reason
                .folder
                .as_deref()
                .map(|folder| folder.to_string_lossy())
                .unwrap_or_default(),
        );
    }
    push_string(
        &mut payload,
        &failure.map(QuitSaveFailure::detail).unwrap_or_default(),
    );
    encode_packet(&[(SECTION_STATE_SAVED, payload)])
}

/// The window layout saved in the settings, laid out as the command that
/// sets it, see [`read_window_layout`], then the queue's column widths.
fn encode_window_layout_event(
    layout: &WindowLayout,
    queue_columns: &QueueColumnWidths,
    keyboard_shortcuts: &KeyboardShortcuts,
) -> Vec<u8> {
    let geometry = layout.geometry.unwrap_or(WindowGeometry {
        x: 0,
        y: 0,
        width: 0,
        height: 0,
    });
    let mut payload = Vec::with_capacity(35);
    push_u8(&mut payload, u8::from(layout.geometry.is_some()));
    payload.extend_from_slice(&geometry.x.to_le_bytes());
    payload.extend_from_slice(&geometry.y.to_le_bytes());
    push_u32(&mut payload, geometry.width);
    push_u32(&mut payload, geometry.height);
    push_u8(&mut payload, u8::from(layout.maximized));
    payload.extend_from_slice(&layout.sidebar_width_ratio.unwrap_or(-1.0).to_le_bytes());
    payload.extend_from_slice(&layout.queue_height_ratio.unwrap_or(-1.0).to_le_bytes());
    push_u8(&mut payload, layout.visualization_mode);
    push_u8(&mut payload, u8::from(layout.follow_current_track));
    push_u8(&mut payload, u8::from(layout.panes_locked));
    push_queue_column_widths(&mut payload, queue_columns);
    push_keyboard_shortcuts(&mut payload, keyboard_shortcuts);
    encode_packet(&[(SECTION_WINDOW_LAYOUT, payload)])
}

fn encode_stopped_event() -> Vec<u8> {
    encode_packet(&[(SECTION_STOPPED, Vec::new())])
}

/// A stop the UI did not ask for: the stopped section with the reason.
fn encode_failure_event(message: &str) -> Vec<u8> {
    let payload = encode_error_section(&BridgeError::error(ErrorCategory::System, message));
    encode_packet(&[(SECTION_ERROR, payload), (SECTION_STOPPED, Vec::new())])
}

fn encode_search_results_frame(frame: &BridgeSearchResultsFrame) -> Vec<u8> {
    let mut out = Vec::with_capacity(64 + frame.rows.len() * 128);
    push_u8(&mut out, b'S');
    // Version 5 added each row's cover stamp; version 6 the suggestion
    // after the totals; version 7 whether the rows refresh those of the
    // same query after a library change (#1045).
    push_u8(&mut out, 7);
    push_u16(&mut out, clamp_u16(frame.rows.len()));
    push_u32(&mut out, frame.seq);
    for total in frame.totals {
        push_u32(&mut out, total);
    }
    push_string(&mut out, &frame.suggestion);
    push_u8(&mut out, u8::from(frame.refresh));
    for row in &frame.rows {
        let row_type = match row.row_type {
            BridgeSearchResultRowType::Artist => 1u8,
            BridgeSearchResultRowType::Album => 2u8,
            BridgeSearchResultRowType::Track => 3u8,
        };
        push_u8(&mut out, row_type);
        push_f32(&mut out, row.score);
        push_i32(&mut out, row.year.unwrap_or(i32::MIN));
        push_u16(&mut out, row.track_number.map_or(0, clamp_u32_to_u16));
        push_u32(&mut out, row.count);
        push_f32(&mut out, row.length_seconds.unwrap_or(-1.0));
        push_string(&mut out, &row.label);
        push_string(&mut out, &row.artist);
        push_string(&mut out, &row.album);
        push_string(&mut out, &row.root_label);
        push_string(&mut out, &row.genre);
        push_string(&mut out, &row.cover_path);
        push_u64(&mut out, row.cover_stamp);
        push_string(&mut out, &row.artist_key);
        push_string(&mut out, &row.album_key);
        push_string(&mut out, &row.section_key);
        push_string(&mut out, &row.track_key);
        push_string(&mut out, &row.track_path);
        push_string(&mut out, &row.match_detail);
    }
    out
}

fn encode_packet(sections: &[(u16, Vec<u8>)]) -> Vec<u8> {
    let sections: Vec<(u16, &[u8])> = sections
        .iter()
        .map(|(bit, payload)| (*bit, payload.as_slice()))
        .collect();
    encode_packet_sections(&sections)
}

#[cfg(test)]
thread_local! {
    /// How many packets this thread has built.
    static PACKETS_ENCODED: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// Build a packet from sections in the order of their bits.
fn encode_packet_sections(sections: &[(u16, &[u8])]) -> Vec<u8> {
    #[cfg(test)]
    PACKETS_ENCODED.with(|count| count.set(count.get() + 1));
    let mut section_mask = 0u16;
    let mut total_length = 12u32;
    for (bit, payload) in sections {
        section_mask |= *bit;
        total_length = total_length
            .saturating_add(4)
            .saturating_add(clamp_u32(payload.len()));
    }

    let mut out = Vec::with_capacity(usize_from_u32(total_length));
    push_u32(&mut out, SNAPSHOT_MAGIC);
    push_u32(&mut out, total_length);
    push_u16(&mut out, section_mask);
    push_u16(&mut out, 0);
    for (_, payload) in sections {
        push_u32(&mut out, clamp_u32(payload.len()));
        out.extend_from_slice(payload);
    }
    out
}

/// The sections of a packet built by [`encode_packet_sections`].
fn split_packet(packet: &[u8]) -> Vec<(u16, &[u8])> {
    let mut sections = Vec::new();
    let Some(mask) = packet
        .get(8..10)
        .map(|bytes| u16::from_le_bytes([bytes[0], bytes[1]]))
    else {
        return sections;
    };
    let mut offset = 12;
    for bit in (0..16).map(|shift| 1u16 << shift) {
        if mask & bit == 0 {
            continue;
        }
        let Some(len) = packet
            .get(offset..offset + 4)
            .and_then(|bytes| bytes.try_into().ok())
            .map(|bytes| usize_from_u32(u32::from_le_bytes(bytes)))
        else {
            break;
        };
        offset += 4;
        let Some(payload) = packet.get(offset..offset + len) else {
            break;
        };
        sections.push((bit, payload));
        offset += len;
    }
    sections
}

/// The packet for a snapshot that replaces `older`, which the UI has not
/// taken. The bridge sends a section such as the queue only when it
/// changed, so one the older snapshot had and this one lacks is still
/// current and is kept.
fn merge_snapshot(newer: &[(u16, Vec<u8>)], older: Option<&[u8]>) -> Vec<u8> {
    let Some(older) = older else {
        return encode_packet(newer);
    };
    let mut sections: Vec<(u16, &[u8])> = newer
        .iter()
        .map(|(bit, payload)| (*bit, payload.as_slice()))
        .collect();
    for (bit, payload) in split_packet(older) {
        if !sections.iter().any(|(newer_bit, _)| *newer_bit == bit) {
            sections.push((bit, payload));
        }
    }
    sections.sort_by_key(|(bit, _)| *bit);
    encode_packet_sections(&sections)
}

fn encode_playback_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let mut out = Vec::new();
    let state = match snapshot.playback.state {
        PlaybackState::Stopped => 0u8,
        PlaybackState::Playing => 1u8,
        PlaybackState::Paused => 2u8,
    };
    let repeat_mode = match snapshot.playback.repeat_mode {
        RepeatMode::Off => 0u8,
        RepeatMode::One => 1u8,
        RepeatMode::All => 2u8,
    };
    let current_queue_index = snapshot.playback.current_queue_index.map_or(-1, clamp_i32);
    let current_path = snapshot
        .playback
        .current
        .as_ref()
        .map(|path| path_key(path).into_owned())
        .unwrap_or_default();

    push_u8(&mut out, state);
    push_f64(&mut out, snapshot.playback.position.as_secs_f64());
    push_f64(&mut out, snapshot.playback.duration.as_secs_f64());
    push_f32(&mut out, snapshot.playback.volume);
    push_u8(&mut out, repeat_mode);
    push_u8(&mut out, u8::from(snapshot.playback.shuffle_enabled));
    push_i32(&mut out, current_queue_index);
    push_string(&mut out, &current_path);
    push_u64(&mut out, snapshot.playback.muted_channels_mask);
    push_u64(&mut out, snapshot.playback.soloed_channels_mask);
    push_u64(&mut out, snapshot.playback.track_token);
    push_u64(&mut out, snapshot.playback.seek_serial);
    push_u64(&mut out, snapshot.playback.seek_landed_serial);
    // The position above was read at this CLOCK_MONOTONIC time, and
    // advances from it in real time while the flag is set.
    push_u64(&mut out, snapshot.playback.position_sampled_at.as_nanos());
    push_u8(&mut out, u8::from(snapshot.playback.position_advancing));
    push_u64(&mut out, snapshot.play_serial);
    push_replay_gain_report(&mut out, snapshot.playback.replay_gain.as_ref());
    push_u8(&mut out, u8::from(snapshot.playback.stop_after_current));
    let levels = &snapshot.playback.channel_levels;
    let automatic = snapshot.playback.mogg_mode == crate::playback::MoggChannelMode::Automatic;
    let pans = &snapshot.playback.channel_pans;
    let pan_channels = snapshot.playback.pan_channels();
    let include_pan =
        pan_channels != 0 || !pans.is_empty() || snapshot.playback.playback_marker.is_some();
    let include_levels = !levels.is_empty() || automatic || include_pan;
    let include_scrub = snapshot.playback.scrub_id != 0 || include_levels;
    if snapshot.playback.audio_track != 0 || include_scrub {
        push_u32(&mut out, snapshot.playback.audio_track);
    }
    if include_scrub {
        push_u64(&mut out, snapshot.playback.scrub_id);
        push_f64(&mut out, snapshot.playback.scrub_rate);
    }
    if include_levels {
        push_u8(
            &mut out,
            u8::try_from(levels.len()).expect("at most 64 channel levels"),
        );
        out.extend_from_slice(levels);
    }
    if automatic || include_pan {
        push_u8(&mut out, u8::from(automatic));
    }
    if include_pan {
        push_u8(&mut out, pan_channels);
        push_u8(
            &mut out,
            u8::try_from(pans.len()).expect("at most 64 pan values"),
        );
        out.extend(pans.iter().map(|pan| pan.cast_unsigned()));
    }
    if let Some(position) = snapshot.playback.playback_marker {
        push_f64(&mut out, position.as_secs_f64());
        push_u64(&mut out, snapshot.playback.marker_play_serial);
    }
    out
}

/// The `ReplayGain` the output applies to the current track: a u8 for how
/// it was chosen (0 none, while off or before the track plays; 1 the track
/// gain, 2 the album gain, 3 the track gain for want of an album gain, 4
/// the gain for untagged files), the f32 gain, the f32 preamp and the f32
/// gain applied, in dB, a u8 that is 1 when the peak lowered it, a u8 for
/// the gain Auto mode chose (0 in the other modes, 1 the track gain, 2 the
/// album gain), and the u64 token of the track it applies to. Zeros
/// without one.
fn push_replay_gain_report(out: &mut Vec<u8>, report: Option<&ReplayGainReport>) {
    let Some(report) = report else {
        push_u8(out, 0);
        push_f32(out, 0.0);
        push_f32(out, 0.0);
        push_f32(out, 0.0);
        push_u8(out, 0);
        push_u8(out, 0);
        push_u64(out, 0);
        return;
    };
    let applied = &report.applied;
    #[allow(clippy::cast_possible_truncation)] // Gains of at most 60 dB.
    let db = |value: f64| value as f32;
    push_u8(out, applied.source.to_u8());
    push_f32(out, db(applied.gain_db));
    push_f32(out, db(applied.preamp_db));
    push_f32(out, db(applied.applied_db));
    push_u8(out, u8::from(applied.peak_limited));
    push_u8(out, applied.auto.map_or(0, GainChoice::to_u8));
    push_u64(out, report.track_token);
}

/// A nonempty diagnostic is followed by the list of messages for Qt.
/// An empty list leaves a non-scan notice (such as database recovery) as is.
fn push_library_error(out: &mut Vec<u8>, error: Option<&crate::library::LibraryError>) {
    let Some(error) = error.filter(|e| !e.diagnostic.is_empty()) else {
        push_string(out, "");
        return;
    };
    push_string(out, &error.diagnostic);
    push_string(
        out,
        &serde_json::to_string(&error.messages).expect("serializable scan arguments"),
    );
}

fn encode_library_meta_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let mut out = Vec::new();
    let progress = snapshot.library_status.scan_progress.as_ref();
    let roots_completed = progress.map_or(0, |p| clamp_u32(p.roots_completed));
    let roots_total = progress.map_or(0, |p| clamp_u32(p.roots_total));
    let files_discovered = progress.map_or(0, |p| clamp_u32(p.supported_files_discovered));
    let files_processed = progress.map_or(0, |p| clamp_u32(p.supported_files_processed));
    let files_per_second = progress.and_then(|p| p.files_per_second).unwrap_or(0.0);
    let eta_seconds = progress.and_then(|p| p.eta_seconds).unwrap_or(-1.0);
    let files_total = progress.and_then(|p| p.supported_files_total);

    push_u32(&mut out, clamp_u32(snapshot.library.roots.len()));
    push_u32(&mut out, clamp_u32(snapshot.library.tracks.len()));
    push_u32(&mut out, clamp_u32(snapshot.library_artist_count));
    push_u32(&mut out, clamp_u32(snapshot.library_album_count));
    push_u8(&mut out, u8::from(snapshot.library_status.scan_in_progress));
    push_i32(&mut out, snapshot.settings.library_sort_mode.to_i32());
    push_library_error(&mut out, snapshot.library_status.last_error.as_ref());
    push_u32(&mut out, roots_completed);
    push_u32(&mut out, roots_total);
    push_u32(&mut out, files_discovered);
    push_u32(&mut out, files_processed);
    push_f32(&mut out, files_per_second);
    push_f32(&mut out, eta_seconds);
    // The files the scan will have processed when it ends, if it can tell.
    push_u8(&mut out, u8::from(files_total.is_some()));
    push_u32(&mut out, files_total.map_or(0, clamp_u32));
    // Whether the counts and roots are the library's, or the empty start
    // the library worker has not replaced yet, or could not, as when it
    // could not open the database.
    push_u8(&mut out, u8::from(snapshot.library_status.loaded));
    push_u16(&mut out, clamp_u16(snapshot.library.roots.len()));
    for root in &snapshot.library.roots {
        let root_str = path_key(&root.path).into_owned();
        push_string(&mut out, &root_str);
        push_string(&mut out, &root.name);
        // Why the root is not watched for changes; empty if it is.
        let unwatched = snapshot
            .library_status
            .unwatched_roots
            .iter()
            .find(|unwatched| unwatched.path == root.path);
        push_string(
            &mut out,
            unwatched.map_or("", |unwatched| unwatched.reason.as_str()),
        );
        // Whether that is expected, and not a problem to report.
        push_u8(
            &mut out,
            u8::from(unwatched.is_some_and(|unwatched| unwatched.expected)),
        );
        // What the latest scan of the root could not do; empty if nothing.
        let problem = snapshot
            .library_status
            .root_problems
            .iter()
            .find(|problem| problem.path == root.path);
        push_library_error(&mut out, problem.map(|problem| &problem.problem));
        // The tracks that removing the root takes out of the library.
        push_u32(
            &mut out,
            clamp_u32(
                snapshot
                    .library_root_track_counts
                    .get(&root.path)
                    .copied()
                    .unwrap_or(0),
            ),
        );
    }
    out
}

/// A library tree frame: the view state the tree was built with, then the
/// tree's rows (`tree_bytes`, as the tree worker encoded them).
///
/// The view state is a u16 count of the expanded keys and the keys, the
/// saved selection key, the saved top row's key, its f32 offset, and the
/// u32 generation of the latest Show in Library. It travels with the tree
/// rather than with a snapshot: the relay merges a snapshot the UI has not
/// taken into the next one, which may have no tree, and the UI takes trees
/// and snapshots from separate queues, so only the tree's own frame is sure
/// to reach the UI with it. `decodeLibraryTreeFrame` in
/// `ui/src/BinaryBridgeCodec.cpp` reads it.
fn encode_library_tree_frame(snapshot: &BridgeSnapshot, tree_bytes: &[u8]) -> Vec<u8> {
    let keys = &snapshot.library_expanded_keys;
    let keys = &keys[..keys.len().min(usize::from(u16::MAX))];
    let mut out = Vec::with_capacity(
        64 + keys.iter().map(|key| 4 + key.len()).sum::<usize>() + tree_bytes.len(),
    );
    push_u16(&mut out, clamp_u16(keys.len()));
    for key in keys {
        push_string(&mut out, key);
    }
    push_string(&mut out, &snapshot.library_view_selection_key);
    push_string(&mut out, &snapshot.library_view_anchor_key);
    push_f32(&mut out, snapshot.library_view_anchor_offset);
    push_u32(&mut out, snapshot.library_reveal_generation);
    if tree_bytes.is_empty() {
        // A tree of no rows.
        push_u32(&mut out, 0);
    } else {
        out.extend_from_slice(tree_bytes);
    }
    out
}

fn encode_metadata_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let mut out = Vec::new();
    push_string(
        &mut out,
        snapshot.metadata.source_path.as_deref().unwrap_or_default(),
    );
    push_string(&mut out, &snapshot.metadata.title);
    push_string(&mut out, &snapshot.metadata.artist);
    push_string(&mut out, &snapshot.metadata.album);
    push_string(&mut out, &snapshot.metadata.album_artist);
    push_string(&mut out, &snapshot.metadata.genre);
    push_i32(&mut out, snapshot.metadata.year.unwrap_or(i32::MIN));
    push_u32(&mut out, snapshot.metadata.sample_rate_hz.unwrap_or(0));
    push_u32(&mut out, snapshot.metadata.bitrate_kbps.unwrap_or(0));
    push_u16(&mut out, snapshot.metadata.channels.map_or(0, u16::from));
    push_u16(&mut out, snapshot.metadata.bit_depth.map_or(0, u16::from));
    push_string(&mut out, &snapshot.metadata.format_label);
    push_u32(
        &mut out,
        snapshot.metadata.current_bitrate_kbps.unwrap_or(0),
    );
    push_string(
        &mut out,
        snapshot
            .metadata
            .cover_art_path
            .as_deref()
            .unwrap_or_default(),
    );
    push_u64(&mut out, snapshot.metadata.cover_art_stamp);
    push_u32(&mut out, snapshot.metadata.track_number.unwrap_or(0));
    // Optional metadata tail: native decoder order, not inferred from channel count.
    push_u16(&mut out, clamp_u16(snapshot.metadata.channel_labels.len()));
    for label in snapshot
        .metadata
        .channel_labels
        .iter()
        .take(usize::from(u16::MAX))
    {
        push_string(&mut out, label);
    }
    // The library tree rows that hold the track, which the UI marks while
    // they are collapsed: a library folder, an artist, an album and a
    // section at most.
    push_u16(&mut out, clamp_u16(snapshot.now_playing_tree_keys.len()));
    for key in snapshot
        .now_playing_tree_keys
        .iter()
        .take(usize::from(u16::MAX))
    {
        push_string(&mut out, key);
    }
    // The path the library holds the track under, which a link can make
    // differ from the track's own; empty when the library does not have it.
    push_string(&mut out, &snapshot.now_playing_library_path);
    // The tracks on the album, or 0 when unknown; see
    // `TrackMetadata::shown_track_total`.
    push_u32(&mut out, snapshot.metadata.shown_track_total().unwrap_or(0));
    // Whether the cover is a folder image under a name that holds a cover,
    // such as cover.jpg, which applying artwork overwrites; 0 for another
    // folder image, which it adds a cover file beside, for embedded art
    // and for none.
    out.push(u8::from(
        snapshot
            .metadata
            .cover_art_path
            .as_deref()
            .is_some_and(|path| crate::folder_cover::has_cover_name(std::path::Path::new(path))),
    ));
    if !snapshot.metadata.audio_tracks.is_empty() {
        let tracks = &snapshot.metadata.audio_tracks;
        push_u16(&mut out, clamp_u16(tracks.len()));
        for track in tracks.iter().take(usize::from(u16::MAX)) {
            push_string(&mut out, &track.language);
            push_string(&mut out, &track.title);
            push_string(&mut out, &track.codec);
            push_u8(&mut out, track.channels);
            push_u8(&mut out, u8::from(track.default));
            push_u8(&mut out, u8::from(track.unavailable));
        }
    }
    out
}

fn encode_settings_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let mut out = Vec::new();
    push_f32(&mut out, snapshot.settings.volume);
    push_u32(&mut out, clamp_u32(snapshot.settings.fft_size));
    push_u8(
        &mut out,
        clamp_u8_from_i32(snapshot.settings.spectrogram_view_mode.to_i32()),
    );
    push_f32(&mut out, snapshot.settings.db_range);
    push_u8(&mut out, u8::from(snapshot.settings.display.log_scale));
    push_u8(&mut out, u8::from(snapshot.settings.display.show_fps));
    push_i32(&mut out, snapshot.settings.library_sort_mode.to_i32());
    push_u8(
        &mut out,
        u8::from(snapshot.settings.integrations.system_media_controls_enabled),
    );
    push_u8(
        &mut out,
        clamp_u8_from_i32(snapshot.settings.viewer_fullscreen_mode.to_i32()),
    );
    push_u8(
        &mut out,
        match snapshot.settings.spectrogram_display_mode {
            SpectrogramDisplayMode::Rolling => 0,
            SpectrogramDisplayMode::Centered => 1,
        },
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.show_spectrogram_crosshair),
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.show_spectrogram_scale),
    );
    push_u8(
        &mut out,
        snapshot.settings.display.channel_buttons_visibility,
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.spectrogram_zoom_enabled),
    );
    push_u8(
        &mut out,
        u8::from(
            snapshot
                .settings
                .display
                .prevent_display_sleep_in_fullscreen,
        ),
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.show_level_meter),
    );
    push_u8(&mut out, u8::from(snapshot.settings.library_watch_enabled));
    // The widths, then the generation of the latest request the bridge took.
    push_queue_column_widths(&mut out, &snapshot.settings.queue_columns.widths);
    push_u32(&mut out, snapshot.queue_column_widths_generation);
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.spectrogram_frequency_cap),
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.integrations.lastfm_show_scrobble_progress),
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.show_fullscreen_title_strip),
    );
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.stretch_short_tracks),
    );
    // The volume requests taken: see `BridgeSnapshot::volume_requests_taken`.
    push_u64(&mut out, snapshot.volume_requests_taken);
    // The keyboard shortcuts, as command 80 lays them out, with the
    // generation of the latest request the bridge took.
    push_keyboard_shortcuts(&mut out, &snapshot.settings.keyboard_shortcuts);
    push_u32(&mut out, snapshot.keyboard_shortcuts_generation);
    // ReplayGain, as command 81 lays it out, then whether the status bar
    // shows the gain, as command 82 does.
    push_replay_gain_settings(&mut out, &snapshot.settings.replay_gain);
    push_u8(
        &mut out,
        u8::from(snapshot.settings.show_replay_gain_in_status_bar),
    );
    // Whether a track too short to scrobble is sent as now playing, as
    // command 87 lays it out, then, last, whether a scrobble is sent once
    // its play ends, as command 88 does.
    let integrations = &snapshot.settings.integrations;
    push_u8(
        &mut out,
        u8::from(integrations.lastfm_now_playing_short_tracks),
    );
    push_u8(
        &mut out,
        u8::from(integrations.lastfm_send_scrobbles_at_play_end),
    );
    push_audio_output(&mut out, snapshot);
    push_u8(
        &mut out,
        u8::from(snapshot.settings.display.show_frequency_legend),
    );
    push_u8(&mut out, u8::from(snapshot.settings.include_videos));
    out
}

fn push_audio_output(out: &mut Vec<u8>, snapshot: &BridgeSnapshot) {
    // Command 91: preferred ID, display name and disconnect policy.
    let output = &snapshot.settings.audio_output;
    let device = output.device.as_ref();
    push_string(out, device.map_or("", |d| d.id.as_str()));
    push_string(out, device.map_or("", |d| d.name.as_str()));
    push_u8(out, u8::from(output.pause_on_disconnect));
    push_u32(out, clamp_u32(snapshot.audio_devices.len()));
    for device in snapshot.audio_devices.iter() {
        push_string(out, &device.id);
        push_string(out, &device.name);
    }
}

/// The `ReplayGain` settings as command 81 lays them out: the u8 mode (0
/// off, 1 track, 2 album, 3 auto), then the f32 preamp and the f32 gain for files
/// without gain tags, in dB.
fn push_replay_gain_settings(out: &mut Vec<u8>, settings: &ReplayGainSettings) {
    push_u8(out, settings.mode.to_u8());
    push_f32(out, settings.preamp_db);
    push_f32(out, settings.untagged_db);
}

fn read_replay_gain_settings(reader: &mut BinaryReader<'_>) -> Result<ReplayGainSettings, String> {
    let mode = match reader.read_u8()? {
        0 => ReplayGainMode::Off,
        1 => ReplayGainMode::Track,
        2 => ReplayGainMode::Album,
        3 => ReplayGainMode::Auto,
        _ => return Err("unknown ReplayGain mode".to_string()),
    };
    let preamp_db = reader.read_f32()?;
    let untagged_db = reader.read_f32()?;
    if !preamp_db.is_finite() || !untagged_db.is_finite() {
        return Err("ReplayGain gains must be finite".to_string());
    }
    Ok(ReplayGainSettings {
        mode,
        preamp_db,
        untagged_db,
    }
    .clamped())
}

fn encode_lastfm_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
    let mut out = Vec::new();
    let auth_state = match snapshot.lastfm.auth_state {
        crate::lastfm::AuthState::Disconnected => 0u8,
        crate::lastfm::AuthState::AwaitingBrowserApproval => 1u8,
        crate::lastfm::AuthState::Connected => 2u8,
        crate::lastfm::AuthState::ReauthRequired => 3u8,
        crate::lastfm::AuthState::Error => 4u8,
    };
    push_u8(&mut out, u8::from(snapshot.lastfm.enabled));
    push_u8(&mut out, u8::from(snapshot.lastfm.build_configured));
    push_u8(&mut out, auth_state);
    // The UI shows only the scrobbles that wait, not one on its way.
    push_u32(&mut out, clamp_u32(snapshot.lastfm.waiting_scrobble_count));
    push_string(&mut out, &snapshot.lastfm.username);
    push_lastfm_status(&mut out, &snapshot.lastfm);
    push_string(&mut out, &snapshot.lastfm.auth_url);
    // Scrobbling paused, then the scrobble progress indicator.
    push_u8(&mut out, u8::from(snapshot.lastfm_scrobbling_paused));
    let indicator = &snapshot.scrobble_indicator;
    push_u8(&mut out, indicator.state.code());
    push_u8(&mut out, indicator.ineligibility.code());
    push_u32(&mut out, indicator.listened_ms);
    push_u32(&mut out, indicator.threshold_ms);
    push_string(&mut out, &indicator.message);
    // The scrobbles dropped unsent in this run, last.
    push_u32(&mut out, clamp_u32(snapshot.lastfm.dropped_scrobble_count));
    out
}

/// Last.fm's status as the UI words it, never as a sentence: the u8 status
/// kind, the u8 kind of the request failure it tells (0 for none), an i32
/// code (the HTTP status, Last.fm's error code or its ignore code), a u32
/// count of scrobbles, a u32 delay in ms, then two strings: the reason the
/// system, the keyring or Last.fm gave, or the artist, and the title. Then
/// the queue file's problems: the u8 load problem kind with its path and
/// reason, and a u8 that is 1 when the queue could not be saved, with its
/// path and reason. Values a kind has not are 0 or empty.
fn push_lastfm_status(out: &mut Vec<u8>, lastfm: &crate::lastfm::RuntimeState) {
    use crate::lastfm::{QueueLoadProblem, RequestFailureKind, Status};

    let status = &lastfm.status;
    let failure = match status {
        Status::RequestFailed(failure)
        | Status::ScrobblesStayQueued(failure)
        | Status::Retrying { failure, .. } => Some(failure),
        _ => None,
    };
    let (code, count, delay, text, title) = match status {
        Status::SessionKeyUnreadable { reason }
        | Status::SessionKeyNotSaved { reason }
        | Status::SessionKeyNotRemoved { reason } => (0, 0, None, reason.as_str(), ""),
        Status::NowPlaying { artist, title } => (0, 0, None, artist.as_str(), title.as_str()),
        Status::RequestFailed(failure) | Status::ScrobblesStayQueued(failure) => {
            (failure.code(), 0, None, failure.reason(), "")
        }
        Status::Retrying { failure, delay } => {
            (failure.code(), 0, Some(*delay), failure.reason(), "")
        }
        Status::DailyLimitReached { delay } => (0, 0, Some(*delay), "", ""),
        Status::ScrobblesIgnored { count, reason } => {
            (reason.code, *count, None, reason.text.as_str(), "")
        }
        Status::None
        | Status::NotConfigured
        | Status::NoPendingConnection
        | Status::SessionKeyMissing
        | Status::SessionExpired
        | Status::ScrobblesSent => (0, 0, None, "", ""),
    };
    push_u8(out, status.kind() as u8);
    push_u8(
        out,
        failure.map_or(
            RequestFailureKind::None,
            crate::lastfm::RequestFailure::kind,
        ) as u8,
    );
    push_i32(out, clamp_i64_to_i32(code));
    push_u32(out, clamp_u32(count));
    push_u32(
        out,
        delay.map_or(0, |delay| {
            u32::try_from(delay.as_millis()).unwrap_or(u32::MAX)
        }),
    );
    push_string(out, text);
    push_string(out, title);

    let (load_kind, load_path, load_reason) = match &lastfm.queue_load_problem {
        None => (0, String::new(), ""),
        Some(problem @ QueueLoadProblem::MovedAside { kept_as }) => {
            (problem.kind() as u8, kept_as.display().to_string(), "")
        }
        Some(problem @ QueueLoadProblem::Unreadable { path, reason }) => (
            problem.kind() as u8,
            path.display().to_string(),
            reason.as_str(),
        ),
    };
    push_u8(out, load_kind);
    push_string(out, &load_path);
    push_string(out, load_reason);
    match &lastfm.queue_save_problem {
        None => {
            push_u8(out, 0);
            push_string(out, "");
            push_string(out, "");
        }
        Some(problem) => {
            push_u8(out, 1);
            push_string(out, &problem.path.display().to_string());
            push_string(out, &problem.reason);
        }
    }
}

fn clamp_i64_to_i32(value: i64) -> i32 {
    i32::try_from(value).unwrap_or(if value < 0 { i32::MIN } else { i32::MAX })
}

fn clamp_u16(value: usize) -> u16 {
    u16::try_from(value).unwrap_or(u16::MAX)
}

fn clamp_u32_to_u16(value: u32) -> u16 {
    u16::try_from(value).unwrap_or(u16::MAX)
}

fn clamp_u32(value: usize) -> u32 {
    u32::try_from(value).unwrap_or(u32::MAX)
}

fn clamp_i32(value: usize) -> i32 {
    i32::try_from(value).unwrap_or(i32::MAX)
}

fn clamp_u8_from_i32(value: i32) -> u8 {
    u8::try_from(value).unwrap_or_default()
}

fn usize_from_u32(value: u32) -> usize {
    match usize::try_from(value) {
        Ok(value) => value,
        Err(_) => usize::MAX,
    }
}

fn usize_from_i32(value: i32) -> Result<usize, String> {
    usize::try_from(value).map_err(|_| format!("binary command index out of range: {value}"))
}

fn parse_f32(value: f64) -> Result<f32, String> {
    if value < f64::from(f32::MIN) || value > f64::from(f32::MAX) {
        return Err("set_volume value is out of range".to_string());
    }
    value
        .to_string()
        .parse::<f32>()
        .map_err(|_| "set_volume value could not be represented".to_string())
}

fn waveform_coverage_millis(coverage_seconds: f32) -> u32 {
    let seconds = if coverage_seconds.is_finite() {
        coverage_seconds.max(0.0)
    } else {
        0.0
    };
    let millis = Duration::try_from_secs_f32(seconds)
        .map_or(u128::from(u32::MAX), |duration| duration.as_millis());
    u32::try_from(millis).unwrap_or(u32::MAX)
}

pub(super) fn push_u8(out: &mut Vec<u8>, value: u8) {
    out.push(value);
}

pub(super) fn push_u16(out: &mut Vec<u8>, value: u16) {
    out.extend_from_slice(&value.to_le_bytes());
}

pub(super) fn push_u32(out: &mut Vec<u8>, value: u32) {
    out.extend_from_slice(&value.to_le_bytes());
}

pub(super) fn push_i32(out: &mut Vec<u8>, value: i32) {
    out.extend_from_slice(&value.to_le_bytes());
}

pub(super) fn push_f32(out: &mut Vec<u8>, value: f32) {
    out.extend_from_slice(&value.to_le_bytes());
}

pub(super) fn push_u64(out: &mut Vec<u8>, value: u64) {
    out.extend_from_slice(&value.to_le_bytes());
}

pub(super) fn push_f64(out: &mut Vec<u8>, value: f64) {
    out.extend_from_slice(&value.to_le_bytes());
}

/// Append a u32 byte length and the UTF-8 bytes. No string the bridge sends
/// comes near 4 GiB, and no frame could hold one, so one that did would be
/// sent empty rather than cut inside a character.
pub(super) fn push_string(out: &mut Vec<u8>, value: &str) {
    let Ok(len) = u32::try_from(value.len()) else {
        push_u32(out, 0);
        return;
    };
    push_u32(out, len);
    out.extend_from_slice(value.as_bytes());
}

#[allow(clippy::too_many_lines)]
fn compute_analysis_delta(s: &BridgeSnapshot, emit_state: &mut AnalysisEmitState) -> AnalysisDelta {
    let waveform_changed = s.analysis.waveform_peaks != emit_state.last_waveform_peaks;
    let waveform_coverage_millis = waveform_coverage_millis(s.analysis.waveform_coverage_seconds);
    let waveform_meta_changed = waveform_coverage_millis
        != emit_state.last_waveform_coverage_millis
        || s.analysis.waveform_complete != emit_state.last_waveform_complete
        || s.analysis.waveform_ends_early != emit_state.last_waveform_ends_early
        || s.analysis.track_token != emit_state.last_track_token;
    let waveform_peaks_u8 = if waveform_changed {
        emit_state
            .last_waveform_peaks
            .clone_from(&s.analysis.waveform_peaks);
        downsample_waveform_peaks(&s.analysis.waveform_peaks, 1024)
            .into_iter()
            .map(to_u8_norm)
            .collect()
    } else {
        Vec::new()
    };
    emit_state.last_waveform_coverage_millis = waveform_coverage_millis;
    emit_state.last_waveform_complete = s.analysis.waveform_complete;
    emit_state.last_waveform_ends_early = s.analysis.waveform_ends_early;
    emit_state.last_track_token = s.analysis.track_token;

    let has_payload = waveform_changed || waveform_meta_changed;
    if has_payload {
        emit_state.analysis_frame_seq = emit_state.analysis_frame_seq.wrapping_add(1);
    }

    AnalysisDelta {
        changed: has_payload,
        sample_rate_hz: s.analysis.sample_rate_hz,
        frame_seq: emit_state.analysis_frame_seq,
        waveform_changed,
        waveform_whole_and_empty: s.analysis.waveform_complete
            && s.analysis.waveform_peaks.is_empty(),
        waveform_coverage_millis,
        waveform_end_flags: waveform_end_flags(&s.analysis),
        track_token: s.analysis.track_token,
        waveform_peaks_u8,
    }
}

/// The analysis frame's flags for a waveform that reached the end of its
/// file, or the cut of a file that ends early.
fn waveform_end_flags(analysis: &crate::analysis::AnalysisSnapshot) -> u8 {
    let mut flags = 0u8;
    if analysis.waveform_complete {
        flags |= ANALYSIS_FLAG_WAVEFORM_COMPLETE;
    }
    if analysis.waveform_ends_early {
        flags |= ANALYSIS_FLAG_WAVEFORM_ENDS_EARLY;
    }
    flags
}

fn to_u8_norm(v: f32) -> u8 {
    let clamped = v.clamp(0.0, 1.0);
    round_clamped_to_u8(f64::from(clamped) * 255.0)
}

fn round_clamped_to_u8(value: f64) -> u8 {
    let clamped = value.round().clamp(0.0, 255.0);
    clamped
        .to_string()
        .parse::<u16>()
        .ok()
        .and_then(|value| u8::try_from(value).ok())
        .unwrap_or(u8::MAX)
}

/// Encode an analysis frame for the binary bridge protocol.
/// Streaming spectrogram fields (rows, channels, reset) are always zero.
///
/// ```text
/// [0]      u8   magic = 0xA1
/// [1..5]   u32  sample_rate_hz
/// [5]      u8   flags (ANALYSIS_FLAG_*)
/// [6..8]   u16  waveform peak count
/// [8..12]  u32  waveform coverage, ms
/// [12..14] u16  rows = 0
/// [14..16] u16  bins = 0
/// [16..20] u32  frame sequence
/// [20]     u8   channels = 0
/// [21..29] u64  track token of the waveform state
/// [29..]        waveform peaks, with ANALYSIS_FLAG_WAVEFORM; none for an
///               overview whole and empty
/// ```
fn encode_analysis_frame(delta: &AnalysisDelta) -> Vec<u8> {
    // A frame without a change would repeat the last sequence number, and
    // the UI would discard it.
    if !delta.changed {
        return Vec::new();
    }
    let waveform_len = delta.waveform_peaks_u8.len();

    let mut flags = 0u8;
    if (delta.waveform_changed && waveform_len > 0) || delta.waveform_whole_and_empty {
        flags |= ANALYSIS_FLAG_WAVEFORM;
    }
    flags |= delta.waveform_end_flags;
    // A frame without flags still tells the UI that the coverage, the
    // completeness or the cut changed, as when a track change clears them.

    let waveform_len_u16 = clamp_u16(waveform_len);
    // Streaming spectrogram fields are zero (rows=0, bins=0, channels=0).
    let payload_len = ANALYSIS_FRAME_HEADER + usize::from(waveform_len_u16);

    let mut out = Vec::with_capacity(4 + payload_len);
    out.extend_from_slice(&clamp_u32(payload_len).to_le_bytes());
    out.push(ANALYSIS_FRAME_MAGIC);
    out.extend_from_slice(&delta.sample_rate_hz.to_le_bytes());
    out.push(flags);
    out.extend_from_slice(&waveform_len_u16.to_le_bytes());
    out.extend_from_slice(&delta.waveform_coverage_millis.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes()); // row_count = 0
    out.extend_from_slice(&0u16.to_le_bytes()); // bin_count = 0
    out.extend_from_slice(&delta.frame_seq.to_le_bytes());
    out.push(0); // channel_count = 0
    out.extend_from_slice(&delta.track_token.to_le_bytes());

    if (flags & ANALYSIS_FLAG_WAVEFORM) != 0 {
        out.extend_from_slice(&delta.waveform_peaks_u8[..usize::from(waveform_len_u16)]);
    }

    out
}

/// Binary frame layout for precomputed spectrogram chunks:
/// ```text
/// [0]      u8   magic = 0xA2, or 0xA3 for a pair
/// [1..9]   u64  track_token
/// [9..17]  u64  generation
/// [17..19] u16  bins_per_column
/// [19..21] u16  column_count
/// [21]     u8   channel_count
/// [22..26] u32  start_column_index
/// [26..30] u32  total_columns_estimate
/// [30..34] u32  sample_rate_hz
/// [34..38] u32  hop_size
/// [38..42] f32  coverage_seconds
/// [42]     u8   complete (0 or 1)
/// [43]     u8   buffer_reset (0 or 1)
/// [44]     u8   clear_history (0 or 1)
/// [45..49] u32  widget_width (the session's, in logical pixels; 0 = unknown)
/// [49..53] u32  fft_size (a bin is sample_rate_hz / fft_size Hz; 0 = unknown)
/// [53..61] u64  track_frames (the file's, for its sessions' ends; 0 = unknown)
/// [61..65] u32  end_column (where the session's centered view ends; 0 = unknown)
/// [65]     u8   column_placement (on a reset: 0 = in order, 1 = by column)
/// [66..74] u64  replaces_token (a hand-over: the columns of the tokens from
///               this one to track_token are track_token's from now on; 0 = none)
/// [74..78] only for magic 0xA3: mode, first and second channel, reserved byte
/// [74..]   (78.. for pairs) column_data (column_count × channel_count × bins_per_column bytes)
/// ```
fn encode_precomputed_spectrogram_chunk(chunk: &PrecomputedSpectrogramChunk) -> Vec<u8> {
    let header_len = if chunk.pair.is_some() { 78 } else { 74 };
    let data_len = chunk.columns_u8.len();
    let total_len = header_len + data_len;

    let mut out = Vec::with_capacity(4 + total_len);
    // Frame length prefix (excluding the 4-byte length itself).
    out.extend_from_slice(&clamp_u32(total_len).to_le_bytes());
    out.push(if chunk.pair.is_some() {
        0xA3
    } else {
        PRECOMPUTED_SPECTROGRAM_MAGIC
    });
    out.extend_from_slice(&chunk.track_token.to_le_bytes());
    out.extend_from_slice(&chunk.generation.to_le_bytes());
    out.extend_from_slice(&chunk.bins_per_column.to_le_bytes());
    out.extend_from_slice(&chunk.column_count.to_le_bytes());
    out.push(chunk.channel_count);
    out.extend_from_slice(&chunk.start_column_index.to_le_bytes());
    out.extend_from_slice(&chunk.total_columns_estimate.to_le_bytes());
    out.extend_from_slice(&chunk.sample_rate_hz.to_le_bytes());
    out.extend_from_slice(&chunk.hop_size.to_le_bytes());
    out.extend_from_slice(&chunk.coverage_seconds.to_le_bytes());
    out.push(u8::from(chunk.complete));
    out.push(u8::from(chunk.buffer_reset));
    out.push(u8::from(chunk.clear_history));
    out.extend_from_slice(&chunk.widget_width.to_le_bytes());
    out.extend_from_slice(&chunk.fft_size.to_le_bytes());
    out.extend_from_slice(&chunk.track_frames.to_le_bytes());
    out.extend_from_slice(&chunk.end_column.to_le_bytes());
    out.push(u8::from(
        chunk.column_placement == ColumnPlacement::ByColumn,
    ));
    out.extend_from_slice(&chunk.replaces_token.to_le_bytes());
    if let Some(pair) = chunk.pair {
        out.extend_from_slice(&pair.tag().to_le_bytes());
    }
    out.extend_from_slice(&chunk.columns_u8);
    out
}

fn downsample_waveform_peaks(peaks: &[f32], max_points: usize) -> Vec<f32> {
    if peaks.len() <= max_points || max_points == 0 {
        return peaks.to_vec();
    }
    let mut out = Vec::with_capacity(max_points);
    for i in 0..max_points {
        let start = i * peaks.len() / max_points;
        let mut end = (i + 1) * peaks.len() / max_points;
        if end <= start {
            end = (start + 1).min(peaks.len());
        }
        let mut peak = 0.0f32;
        for &v in &peaks[start..end] {
            if v > peak {
                peak = v;
            }
        }
        out.push(peak);
    }
    out
}

#[cfg(test)]
mod error_packet_tests {
    use super::{encode_error_event, encode_failure_event, BridgeError, ErrorCategory};

    /// The error section of `category`, `severity`, `subject`, and `message`.
    fn error_section(category: u8, severity: u8, subject: &str, message: &str) -> Vec<u8> {
        error_section_with_detail(category, severity, subject, message, "")
    }

    fn error_section_with_detail(
        category: u8,
        severity: u8,
        subject: &str,
        message: &str,
        detail: &str,
    ) -> Vec<u8> {
        error_section_of(category, severity, [subject, message, detail], false)
    }

    /// The error section of `category` and `severity`, with the subject, the
    /// message and the system's text, and whether the subject failed to play.
    fn error_section_of(
        category: u8,
        severity: u8,
        texts: [&str; 3],
        failed_to_play: bool,
    ) -> Vec<u8> {
        let mut section = vec![category, severity];
        for text in texts {
            section.extend_from_slice(&u32::try_from(text.len()).unwrap().to_le_bytes());
            section.extend_from_slice(text.as_bytes());
        }
        section.push(u8::from(failed_to_play));
        section
    }

    #[test]
    fn the_spectrogram_effective_zoom_is_the_decoders() {
        // Qt's effectiveZoomLocked calls this; the decoder reckons the
        // centered view's window with the same function, rounding and all.
        let render = super::ferrous_ffi_spectrogram_render_zoom(8_000, 300, 0.57);
        let zoom = super::ferrous_ffi_spectrogram_effective_zoom(8_000, 300, render);
        assert_eq!(
            zoom.to_bits(),
            crate::analysis::spectrogram_effective_zoom(8_000, 300, render).to_bits()
        );
        assert!(zoom < 1.0);
        assert_eq!((1_680.0_f64 / zoom).ceil(), 1_681.0);
    }

    #[test]
    fn the_spectrogram_decoded_end_is_the_decoders() {
        // Qt predicts where a session at another zoom ends with this, as
        // the decoder places its views (issue 436): 561,124 frames at
        // 8 kHz end at column 1868 at zoom 0.57, though the 1638 columns of
        // zoom 0.5 come to 1867 of its columns.
        for (frames, fft, zoom) in [
            (561_124, 2_048, 0.57_f32),
            (561_124, 2_048, 0.5),
            (1_023, 2_048, 1.0),
        ] {
            assert_eq!(
                super::ferrous_ffi_spectrogram_decoded_end_column(frames, fft, zoom, 8_000),
                crate::analysis::spectrogram_decoded_end_column(frames, 2_048, zoom, 8_000)
            );
        }
        assert_eq!(
            super::ferrous_ffi_spectrogram_decoded_end_column(561_124, 2_048, 0.57, 8_000),
            1_868
        );
        assert_eq!(
            super::ferrous_ffi_spectrogram_decoded_end_column(561_124, 2_048, 0.5, 8_000),
            1_638
        );
        assert_eq!(
            super::ferrous_ffi_spectrogram_decoded_end_column(1_023, 2_048, 1.0, 8_000),
            0
        );
    }

    #[test]
    fn failure_packet_layout_matches_the_qt_decoder() {
        // Mirrored by BridgeClientTest::backendFailurePacketShowsStoppedState.
        let message = "The Ferrous backend stopped.";
        let section = error_section(0, 1, "", message);
        let mut expected = Vec::new();
        expected.extend_from_slice(&0xFE55_0001_u32.to_le_bytes());
        expected.extend_from_slice(&u32::try_from(20 + section.len()).unwrap().to_le_bytes());
        expected.extend_from_slice(&((1_u16 << 6) | (1_u16 << 7)).to_le_bytes());
        expected.extend_from_slice(&0_u16.to_le_bytes());
        expected.extend_from_slice(&u32::try_from(section.len()).unwrap().to_le_bytes());
        expected.extend_from_slice(&section);
        expected.extend_from_slice(&0_u32.to_le_bytes());
        assert_eq!(encode_failure_event(message), expected);
    }

    #[test]
    fn playback_error_packet_layout_matches_the_qt_decoder() {
        // Mirrored by BridgeClientTest::playbackErrorPacketReachesBridgeError.
        let message = "Couldn't play \u{201c}bad.flac\u{201d} (Resource not found); skipped it.";
        let subject = "/music/bad.flac";
        // A skipped track: a warning, about a track that failed to play.
        let mut section = error_section_of(1, 0, [subject, message, ""], true);
        super::push_string(&mut section, r#"{"code":"skipped"}"#);
        let mut expected = Vec::new();
        expected.extend_from_slice(&0xFE55_0001_u32.to_le_bytes());
        expected.extend_from_slice(&u32::try_from(16 + section.len()).unwrap().to_le_bytes());
        expected.extend_from_slice(&(1_u16 << 6).to_le_bytes());
        expected.extend_from_slice(&0_u16.to_le_bytes());
        expected.extend_from_slice(&u32::try_from(section.len()).unwrap().to_le_bytes());
        expected.extend_from_slice(&section);
        let error = BridgeError {
            failed_to_play: true,
            ..BridgeError::warning(ErrorCategory::Playback, message)
                .about(subject)
                .translated(super::super::ErrorText::Playback(
                    crate::playback::PlaybackErrorOutcome::Skipped,
                ))
        };
        assert_eq!(encode_error_event(&error), expected);
    }

    #[test]
    fn an_errors_system_text_is_sent_apart_from_its_message() {
        // Mirrored by BridgeClientTest::anErrorsSystemTextReachesBridgeErrorApart.
        let error =
            BridgeError::error(ErrorCategory::Settings, "Settings couldn\u{2019}t be saved")
                .about("/c/settings.txt")
                .with_detail("failed to replace /c/settings.txt: Permission denied (os error 13)");
        assert_eq!(
            &encode_error_event(&error)[16..],
            error_section_with_detail(
                6,
                1,
                "/c/settings.txt",
                "Settings couldn\u{2019}t be saved",
                "failed to replace /c/settings.txt: Permission denied (os error 13)"
            )
        );
    }

    #[test]
    fn every_category_and_severity_has_the_value_the_qt_decoder_reads() {
        // Mirrored by BinaryBridgeCodec::ErrorCategory and ErrorSeverity.
        use super::super::ErrorSeverity;
        let categories = [
            (ErrorCategory::System, 0),
            (ErrorCategory::Playback, 1),
            (ErrorCategory::Library, 2),
            (ErrorCategory::Analysis, 3),
            (ErrorCategory::Tags, 4),
            (ErrorCategory::LastFm, 5),
            (ErrorCategory::Settings, 6),
        ];
        for (category, value) in categories {
            for (severity, severity_value) in
                [(ErrorSeverity::Warning, 0), (ErrorSeverity::Error, 1)]
            {
                let error = BridgeError {
                    category,
                    severity,
                    subject: "s".to_string(),
                    message: "m".to_string(),
                    text: None,
                    detail: String::new(),
                    failed_to_play: false,
                };
                let packet = encode_error_event(&error);
                assert_eq!(
                    &packet[16..],
                    error_section(value, severity_value, "s", "m")
                );
            }
        }
    }
}

#[cfg(test)]
mod tests {
    mod protocol;

    use super::super::queue_relay::{QueueRelay, QUEUE_DELTA, QUEUE_FULL, QUEUE_RESYNC};
    use super::super::quit_failure::QuitSaveReason;
    use super::super::{config, BridgeRuntimeOptions};
    use super::super::{QueueEdit, QueueUpdate};
    use super::*;
    use crate::analysis::AnalysisSnapshot;
    use crate::library::{LibraryRoot, LibrarySnapshot, LibraryTrack};
    use crate::playback::{MonotonicTime, PlaybackSnapshot, PlaybackState};
    use crate::save_cause::SaveCause;
    use std::sync::Arc;
    use std::thread;
    use std::time::Instant;

    fn root(path: &str) -> LibraryRoot {
        LibraryRoot {
            path: PathBuf::from(path),
            name: String::new(),
        }
    }

    fn sample_snapshot() -> BridgeSnapshot {
        BridgeSnapshot {
            audio_devices: Arc::default(),
            play_serial: 0,
            playback: PlaybackSnapshot {
                audio_track: 0,
                scrub_id: 0,
                playback_marker: None,
                marker_play_serial: 0,
                scrub_rate: 0.0,
                scrub_travel: Duration::ZERO,
                state: PlaybackState::Playing,
                position: Duration::from_secs(12),
                duration: Duration::from_secs(180),
                current: Some(PathBuf::from("/music/a.flac")),
                current_file: None,
                #[cfg(feature = "gst")]
                recording: None,
                current_queue_index: Some(0),
                current_bitrate_kbps: Some(905),
                volume: 0.75,
                repeat_mode: RepeatMode::Off,
                shuffle_enabled: false,
                stop_after_current: false,
                muted_channels_mask: 0,
                soloed_channels_mask: 0,
                channel_levels: Arc::default(),
                channel_pans: Arc::default(),
                stereo_mix: crate::playback::StereoMix::None,
                mogg_mode: crate::playback::MoggChannelMode::default(),
                track_token: 7,
                seek_serial: 3,
                seek_landed_serial: 2,
                position_sampled_at: MonotonicTime::from_nanos(1_000_000),
                position_advancing: true,
                replay_gain: None,
                play_next: Arc::default(),
                queue_commands: 0,
            },
            analysis: AnalysisSnapshot {
                waveform_peaks: vec![0.1, 0.5, 0.9],
                waveform_coverage_seconds: 0.0,
                waveform_complete: true,
                waveform_ends_early: false,
                sample_rate_hz: 48_000,
                track_token: 0,
            },
            metadata: crate::metadata::TrackMetadata {
                video_token: None,
                video_duration: None,
                audio_tracks: Vec::new(),
                source_path: Some("/music/a.flac".to_string()),
                title: "Sample Track".to_string(),
                artist: "Sample Artist".to_string(),
                album: "Sample Album".to_string(),
                album_artist: "Sample Album Artist".to_string(),
                genre: "Rock".to_string(),
                year: Some(2020),
                track_number: Some(3),
                track_total: Some(8),
                sample_rate_hz: Some(48_000),
                bitrate_kbps: Some(320),
                channels: Some(2),
                channel_labels: vec!["L".to_owned(), "R".to_owned()],
                bit_depth: Some(24),
                format_label: "FLAC".to_string(),
                current_bitrate_kbps: Some(905),
                bitrate_timeline_kbps: vec![905, 877, 901],
                cover_art_path: Some("/music/a.cover.png".to_string()),
                cover_art_stamp: 0x0102_0304_0506_0708,
                cover_read_at: crate::library::CoverReadAt::default(),
                file_fingerprint: None,
            },
            library: Arc::new(LibrarySnapshot {
                roots: vec![root("/music")],
                tracks: crate::library::shared_tracks(vec![LibraryTrack {
                    search_tags: crate::library::SearchTags::default(),
                    path: PathBuf::from("/music/a.flac"),
                    root_path: PathBuf::from("/music"),
                    title: "Sample Track".to_string(),
                    artist: "Sample Artist".to_string(),
                    album: "Sample Album".to_string(),
                    cover_path: "/music/a.cover.png".to_string(),
                    cover_stamp: 0x1112_1314_1516_1718,
                    cover_read_at: crate::library::CoverReadAt::default(),
                    genre: "Rock".to_string(),
                    year: Some(2020),
                    track_no: Some(1),
                    duration_secs: Some(180.0),
                }]),
                ..LibrarySnapshot::default()
            }),
            library_status: crate::library::LibraryStatus {
                loaded: true,
                ..crate::library::LibraryStatus::default()
            },
            queue_details: Arc::default(),
            audio_lengths: Arc::default(),
            library_artist_count: 1,
            library_album_count: 1,
            library_root_track_counts: Arc::new(std::collections::HashMap::from([(
                PathBuf::from("/music"),
                1,
            )])),
            library_expanded_keys: vec!["artist|/music|Sample Artist".to_string()],
            library_view_selection_key: "track|/music/a.flac".to_string(),
            library_view_anchor_key: "artist|/music|Sample Artist".to_string(),
            library_view_anchor_offset: 4.0,
            library_reveal_generation: 0,
            now_playing_tree_keys: vec![
                "root|/music".to_string(),
                "artist|/music|Sample Artist".to_string(),
            ],
            now_playing_library_path: "/library/a.flac".to_string(),
            pre_built_tree_bytes: Some(Arc::new(vec![0, 0, 0, 0])),
            queue_len: 1,
            queue_revision: 1,
            queue_update: Some(QueueUpdate::Full(vec![PathBuf::from("/music/a.flac")])),
            selected_queue_index: Some(0),
            queue_selection_serial: 9,
            queue_undo: QueueUndoState::default(),
            settings: super::super::BridgeSettings {
                volume: 0.75,
                audio_output: AudioOutput::default(),
                replay_gain: crate::playback::ReplayGainSettings::default(),
                show_replay_gain_in_status_bar: true,
                fft_size: 2048,
                spectrogram_view_mode: SpectrogramViewMode::Downmix,
                spectrogram_display_mode: SpectrogramDisplayMode::Rolling,
                viewer_fullscreen_mode: ViewerFullscreenMode::WholeScreen,
                db_range: 132.0,
                display: super::super::BridgeDisplaySettings {
                    log_scale: false,
                    show_fps: false,
                    show_level_meter: true,
                    prevent_display_sleep_in_fullscreen: true,
                    show_fullscreen_title_strip: true,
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
                integrations: super::super::BridgeIntegrationSettings {
                    system_media_controls_enabled: true,
                    lastfm_scrobbling_enabled: true,
                    lastfm_username: "tester".to_string(),
                    lastfm_show_scrobble_progress: true,
                    lastfm_now_playing_short_tracks: true,
                    lastfm_send_scrobbles_at_play_end: false,
                },
                window: WindowLayout::default(),
                queue_columns: super::super::QueueColumnSettings::default(),
                keyboard_shortcuts: super::super::KeyboardShortcuts::default(),
                unknown_lines: Vec::new(),
            },
            queue_column_widths_generation: 0,
            keyboard_shortcuts_generation: 0,
            volume_requests_taken: 0,
            lastfm: crate::lastfm::RuntimeState {
                enabled: true,
                build_configured: true,
                username: "tester".to_string(),
                auth_state: crate::lastfm::AuthState::Connected,
                pending_scrobble_count: 3,
                waiting_scrobble_count: 2,
                dropped_scrobble_count: 4,
                status: crate::lastfm::Status::NowPlaying {
                    artist: "Artist".to_string(),
                    title: "Title".to_string(),
                },
                auth_url: String::new(),
                ..crate::lastfm::RuntimeState::default()
            },
            lastfm_scrobbling_paused: false,
            scrobble_indicator: super::super::ScrobbleIndicator::default(),
        }
    }

    fn parse_packet_header(packet: &[u8]) -> (u32, u32, u16) {
        let magic = u32::from_le_bytes([packet[0], packet[1], packet[2], packet[3]]);
        let len = u32::from_le_bytes([packet[4], packet[5], packet[6], packet[7]]);
        let mask = u16::from_le_bytes([packet[8], packet[9]]);
        (magic, len, mask)
    }

    fn encode_command(cmd_id: u16, payload: &[u8]) -> Vec<u8> {
        let mut out = Vec::with_capacity(COMMAND_HEADER_BYTES + payload.len());
        out.extend_from_slice(&cmd_id.to_le_bytes());
        out.extend_from_slice(&clamp_u32(payload.len()).to_le_bytes());
        out.extend_from_slice(payload);
        out
    }

    fn read_u32(bytes: &[u8], offset: &mut usize) -> u32 {
        let start = *offset;
        let end = start + 4;
        *offset = end;
        u32::from_le_bytes(bytes[start..end].try_into().expect("u32 bytes"))
    }

    fn read_u64(bytes: &[u8], offset: &mut usize) -> u64 {
        let start = *offset;
        let end = start + 8;
        *offset = end;
        u64::from_le_bytes(bytes[start..end].try_into().expect("u64 bytes"))
    }

    fn read_i32(bytes: &[u8], offset: &mut usize) -> i32 {
        let start = *offset;
        let end = start + 4;
        *offset = end;
        i32::from_le_bytes(bytes[start..end].try_into().expect("i32 bytes"))
    }

    fn read_f32(bytes: &[u8], offset: &mut usize) -> f32 {
        let start = *offset;
        let end = start + 4;
        *offset = end;
        f32::from_le_bytes(bytes[start..end].try_into().expect("f32 bytes"))
    }

    fn read_u16(bytes: &[u8], offset: &mut usize) -> u16 {
        let start = *offset;
        let end = start + 2;
        *offset = end;
        u16::from_le_bytes(bytes[start..end].try_into().expect("u16 bytes"))
    }

    fn read_f64(bytes: &[u8], offset: &mut usize) -> f64 {
        let start = *offset;
        let end = start + 8;
        *offset = end;
        f64::from_le_bytes(bytes[start..end].try_into().expect("f64 bytes"))
    }

    fn read_string(bytes: &[u8], offset: &mut usize) -> String {
        let len = usize::try_from(read_u32(bytes, offset)).expect("string length");
        let start = *offset;
        let end = start + len;
        *offset = end;
        String::from_utf8_lossy(&bytes[start..end]).to_string()
    }

    #[test]
    fn waveform_window_protocol_appends_true_downmix_extrema() {
        let window = crate::analysis::WaveformWindow {
            sample_rate_hz: 48_000,
            channel_count: 2,
            start_seconds: 0.0,
            end_seconds: 0.1,
            frames_per_point: 2400,
            extrema: vec![-0.5, 0.5, -0.5, 0.5, -0.25, 0.75, -0.25, 0.75],
            downmix_extrema: vec![0.0, 0.0, -0.25, 0.75],
        };
        let bytes = encode_waveform_window(&window);
        assert_eq!(&bytes[..4], b"WVF2");
        assert_eq!(bytes.len(), 36 + 12 * 4);
        assert_eq!(
            u32::from_le_bytes(bytes[32..36].try_into().expect("point count")),
            2
        );
        assert_eq!(&bytes[68..72], &0.0_f32.to_le_bytes());
        assert_eq!(&bytes[80..84], &0.75_f32.to_le_bytes());
    }

    #[test]
    fn spectral_plot_round_trip_preserves_the_ordered_pair() {
        let parse = |payload: &[u8]| parse_binary_command(&encode_command(92, payload));
        for mode in [2, 3] {
            let tag = [mode, 5, 1, 0];
            let Some(BridgeCommand::Analysis(BridgeAnalysisCommand::SetSpectralPlot(Some(pair)))) =
                parse(&tag).unwrap()
            else {
                panic!("missing pair");
            };
            assert_eq!(pair.phase, mode == 3);
            let mut chunk = test_precomputed_chunk(7, 0);
            chunk.pair = Some(pair);
            let bytes = encode_precomputed_spectrogram_chunk(&chunk);
            assert_eq!(bytes[4], 0xA3);
            assert_eq!(&bytes[78..82], &tag);
            assert_eq!(&bytes[82..], &chunk.columns_u8);
        }
        assert!(matches!(
            parse(&[0; 4]).unwrap(),
            Some(BridgeCommand::Analysis(
                BridgeAnalysisCommand::SetSpectralPlot(None)
            ))
        ));
        for tag in [[2, 0, 0, 0], [1, 1, 2, 0], [3, 1, 2, 1]] {
            assert!(parse(&tag).is_err());
        }
        assert!(parse(&[2, 0, 1]).is_err());
    }

    #[test]
    fn view_anchor_command_decodes_its_track_and_anchor() {
        // Mirrored by BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor.
        let payload = |token: u64, kind: u8, seconds: f64| {
            let mut payload = Vec::new();
            push_u64(&mut payload, token);
            payload.push(kind);
            payload.extend_from_slice(&seconds.to_le_bytes());
            payload
        };
        let parse = |payload: &[u8]| parse_binary_command(&encode_command(78, payload));
        assert!(matches!(
            parse(&payload(7, 1, 42.5)).expect("anchored").expect("command"),
            BridgeCommand::Analysis(BridgeAnalysisCommand::SetSpectrogramViewAnchor {
                track_token: 7,
                center_seconds: Some(seconds),
            }) if (seconds - 42.5).abs() < f64::EPSILON
        ));
        // A view that follows the playhead carries no anchor, whatever the
        // seconds say.
        assert!(matches!(
            parse(&payload(7, 0, f64::NAN))
                .expect("following")
                .expect("command"),
            BridgeCommand::Analysis(BridgeAnalysisCommand::SetSpectrogramViewAnchor {
                track_token: 7,
                center_seconds: None,
            })
        ));
        for bad in [
            payload(7, 1, f64::NAN),
            payload(7, 1, -1.0),
            payload(7, 1, f64::INFINITY),
            payload(7, 2, 1.0),
        ] {
            assert!(parse(&bad).is_err());
        }
        let mut truncated = payload(7, 1, 1.0);
        truncated.pop();
        assert!(parse(&truncated).is_err());
        let mut longer = payload(7, 1, 1.0);
        longer.push(0);
        assert!(parse(&longer).is_err());
    }

    #[test]
    fn batch_removal_command_decodes_all_indices_and_rejects_truncation() {
        let mut payload = Vec::new();
        push_u64(&mut payload, 41);
        push_u32(&mut payload, 3);
        for index in [9, 5, 1] {
            push_u32(&mut payload, index);
        }
        assert!(matches!(
            parse_binary_command(&encode_command(63, &payload)).expect("batch"),
            Some(BridgeCommand::QueueAt {
                revision: 41,
                command: BridgeQueueCommand::RemoveMany(indices),
            }) if indices == vec![9, 5, 1]
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(63, &payload)).is_err());
    }

    #[test]
    fn play_next_commands_decode_their_rows_and_reject_truncation() {
        // Mirrored by BinaryBridgeCodec::encodeCommandTogglePlayNext.
        let mut payload = Vec::new();
        push_u64(&mut payload, 17);
        push_u32(&mut payload, 2);
        for row in [6, 2] {
            push_u32(&mut payload, row);
        }
        assert!(matches!(
            parse_binary_command(&encode_command(83, &payload)).expect("toggle"),
            Some(BridgeCommand::QueueAt {
                revision: 17,
                command: BridgeQueueCommand::TogglePlayNext(rows),
            }) if rows == vec![6, 2]
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(83, &payload)).is_err());
        assert!(matches!(
            parse_binary_command(&encode_command(84, &[])).expect("clear"),
            Some(BridgeCommand::Queue(BridgeQueueCommand::ClearPlayNext))
        ));
        assert!(parse_binary_command(&encode_command(84, &[0])).is_err());
    }

    #[test]
    fn video_audio_selection_needs_a_token_and_a_track_number() {
        let mut payload = Vec::new();
        push_u64(&mut payload, 0x1_0000_0002);
        push_u32(&mut payload, 2);
        let parse = |bytes: &[u8]| parse_binary_command(&encode_command(94, bytes));
        assert!(matches!(
            parse(&payload).unwrap(),
            Some(BridgeCommand::Playback(
                BridgePlaybackCommand::SelectAudioTrack {
                    track_token: 0x1_0000_0002,
                    number: 2
                }
            ))
        ));
        assert!(parse(&payload[..11]).is_err());
        payload.push(0);
        assert!(parse(&payload).is_err());
    }

    #[test]
    fn save_queue_as_playlist_requires_a_revision_and_one_complete_path() {
        let mut payload = Vec::new();
        push_u64(&mut payload, 17);
        push_string(&mut payload, "/fixture/ä.m3u8");
        assert!(matches!(
            parse_binary_command(&encode_command(90, &payload)).unwrap(),
            Some(BridgeCommand::SaveQueueAsPlaylist { revision: 17, path })
                if path == std::path::Path::new("/fixture/ä.m3u8")
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(90, &payload)).is_err());
    }

    #[test]
    fn find_in_queue_commands_decode_and_reject_truncation() {
        // Mirrored by BinaryBridgeCodec::encodeCommandQueueSearch.
        let mut payload = Vec::new();
        push_u32(&mut payload, 9);
        push_string(&mut payload, "artist:\"night café\"");
        assert!(matches!(
            parse_binary_command(&encode_command(86, &payload)).expect("search"),
            Some(BridgeCommand::QueueSearch { seq: 9, query })
                if query == "artist:\"night café\""
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(86, &payload)).is_err());

        // The row to jump to, with the revision its rows showed.
        let mut payload = Vec::new();
        push_u64(&mut payload, 17);
        push_u32(&mut payload, 4);
        assert!(matches!(
            parse_binary_command(&encode_command(85, &payload)).expect("jump"),
            Some(BridgeCommand::QueueAt {
                revision: 17,
                command: BridgeQueueCommand::JumpTo(4),
            })
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(85, &payload)).is_err());
    }

    #[test]
    fn find_in_queue_results_travel_in_a_packet_of_their_own() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        runtime.process_bridge_events([BridgeEvent::QueueSearchResults(QueueSearchFrame {
            seq: 5,
            revision: 12,
            rows: vec![0, 7, 7_000],
            best: Some(7),
        })]);
        let packets = pending_packets(&mut runtime);
        assert_eq!(packets.len(), 1);
        let payload = section(&packets[0], SECTION_QUEUE_SEARCH).expect("the section");
        let mut expected = Vec::new();
        push_u32(&mut expected, 5);
        push_u64(&mut expected, 12);
        push_u32(&mut expected, 7);
        push_u32(&mut expected, 3);
        for row in [0, 7, 7_000] {
            push_u32(&mut expected, row);
        }
        assert_eq!(payload, expected);

        // Nothing found has no best row.
        runtime.process_bridge_events([BridgeEvent::QueueSearchResults(QueueSearchFrame {
            seq: 6,
            revision: 12,
            ..QueueSearchFrame::default()
        })]);
        let packets = pending_packets(&mut runtime);
        let payload = section(&packets[0], SECTION_QUEUE_SEARCH).expect("the section");
        let mut expected = Vec::new();
        push_u32(&mut expected, 6);
        push_u64(&mut expected, 12);
        push_u32(&mut expected, u32::MAX);
        push_u32(&mut expected, 0);
        assert_eq!(payload, expected);
    }

    #[test]
    fn move_rows_command_decodes_its_rows_and_destination() {
        let payload = |how: u8, at: u32, rows: &[u32]| {
            let mut payload = Vec::new();
            push_u64(&mut payload, 12);
            payload.push(how);
            push_u32(&mut payload, at);
            push_u32(&mut payload, u32::try_from(rows.len()).expect("count"));
            for row in rows {
                push_u32(&mut payload, *row);
            }
            payload
        };
        for (how, at, to) in [
            (0, 4, RowsMove::Before(4)),
            (1, 0, RowsMove::Up),
            (2, 0, RowsMove::Down),
        ] {
            let parsed = parse_binary_command(&encode_command(70, &payload(how, at, &[5, 1, 2])))
                .expect("parse")
                .expect("command");
            assert!(
                matches!(
                    &parsed,
                    BridgeCommand::QueueAt {
                        revision: 12,
                        command: BridgeQueueCommand::MoveRows { rows, to: parsed_to },
                    } if *rows == vec![5, 1, 2] && *parsed_to == to
                ),
                "{parsed:?}"
            );
        }
        assert!(parse_binary_command(&encode_command(70, &payload(3, 0, &[1]))).is_err());
        let mut truncated = payload(0, 1, &[1, 2]);
        truncated.pop();
        assert!(parse_binary_command(&encode_command(70, &truncated)).is_err());
    }

    #[test]
    fn queue_items_command_decodes_each_row_and_its_placement() {
        let payload = |placement: u8| {
            let mut payload = vec![placement];
            push_u64(&mut payload, 33);
            push_u32(&mut payload, 2);
            push_u32(&mut payload, 4);
            payload.push(0);
            push_u32(&mut payload, 2);
            push_string(&mut payload, "/music/a.flac");
            push_string(&mut payload, "/music/b.flac");
            payload.push(1);
            push_string(&mut payload, "artist|/music|Artist");
            payload.push(2);
            push_string(&mut payload, "/music");
            payload.push(3);
            push_string(&mut payload, "artist|/music|Artist");
            push_string(&mut payload, "Album");
            payload
        };
        let items = vec![
            LibraryQueueItem::Paths(vec![
                PathBuf::from("/music/a.flac"),
                PathBuf::from("/music/b.flac"),
            ]),
            LibraryQueueItem::Artist("artist|/music|Artist".to_string()),
            LibraryQueueItem::Root("/music".to_string()),
            LibraryQueueItem::Album {
                artist: "artist|/music|Artist".to_string(),
                album: "Album".to_string(),
            },
        ];
        for (byte, placement) in [
            (0, QueuePlacement::Append),
            (1, QueuePlacement::Replace),
            (
                2,
                QueuePlacement::Insert {
                    revision: 33,
                    at: 2,
                },
            ),
            (3, QueuePlacement::PlayNext),
        ] {
            let parsed = parse_binary_command(&encode_command(69, &payload(byte)))
                .expect("parse")
                .expect("command");
            assert!(
                matches!(
                    &parsed,
                    BridgeCommand::Library(BridgeLibraryCommand::QueueItems {
                        items: parsed_items,
                        placement: parsed_placement,
                    }) if *parsed_items == items && *parsed_placement == placement
                ),
                "{parsed:?}"
            );
        }
        assert!(parse_binary_command(&encode_command(69, &payload(4))).is_err());
        let mut unknown = payload(0);
        unknown[17] = 9;
        assert!(parse_binary_command(&encode_command(69, &unknown)).is_err());
        // An album row without its album.
        let mut no_album = payload(0);
        no_album.truncate(no_album.len() - 9);
        assert!(parse_binary_command(&encode_command(69, &no_album)).is_err());
        let mut huge = vec![0];
        push_u64(&mut huge, 0);
        push_u32(&mut huge, 0);
        push_u32(&mut huge, u32::MAX);
        assert!(parse_binary_command(&encode_command(69, &huge)).is_err());
    }

    #[test]
    fn row_commands_carry_the_revision_the_ui_showed() {
        let with_revision = |fields: &[u32]| {
            let mut payload = Vec::new();
            push_u64(&mut payload, 7);
            for field in fields {
                push_u32(&mut payload, *field);
            }
            payload
        };
        let parse = |cmd_id, payload: &[u8]| {
            parse_binary_command(&encode_command(cmd_id, payload))
                .expect("parse")
                .expect("command")
        };
        assert!(matches!(
            parse(8, &with_revision(&[3])),
            BridgeCommand::QueueAt {
                revision: 7,
                command: BridgeQueueCommand::PlayAt(3)
            }
        ));
        let select = |row: i32| {
            let mut payload = Vec::new();
            push_u64(&mut payload, 7);
            push_u64(&mut payload, u64::MAX - 1);
            push_i32(&mut payload, row);
            payload
        };
        assert!(matches!(
            parse(9, &select(2)),
            BridgeCommand::SelectQueueAt {
                revision: 7,
                serial,
                selected: Some(2)
            } if serial == u64::MAX - 1
        ));
        assert!(matches!(
            parse(9, &select(-1)),
            BridgeCommand::SelectQueueAt { selected: None, .. }
        ));
        // A command without its serial could never be answered.
        assert!(parse_binary_command(&encode_command(9, &with_revision(&[2]))).is_err());
        assert!(matches!(
            parse(10, &with_revision(&[2])),
            BridgeCommand::QueueAt {
                revision: 7,
                command: BridgeQueueCommand::Remove(2)
            }
        ));
        assert!(matches!(
            parse(11, &with_revision(&[1, 4])),
            BridgeCommand::QueueAt {
                revision: 7,
                command: BridgeQueueCommand::Move { from: 1, to: 4 },
            }
        ));
        assert!(matches!(
            parse(12, &[]),
            BridgeCommand::Queue(BridgeQueueCommand::Clear)
        ));
        // A row command without its revision is refused, not misread.
        assert!(parse_binary_command(&encode_command(10, &2u32.to_le_bytes())).is_err());
    }

    /// A string list payload as the Qt encoder writes it.
    fn string_list_payload(values: &[String]) -> Vec<u8> {
        let mut payload = Vec::new();
        push_u32(&mut payload, u32::try_from(values.len()).expect("count"));
        for value in values {
            push_string(&mut payload, value);
        }
        payload
    }

    /// 65,534 ASCII bytes, then characters of 2, 3, and 4 bytes that
    /// straddle the 65,535 bytes a u16 length could hold.
    fn string_past_the_old_length_limit() -> String {
        let text = format!("{}é€😀tail", "a".repeat(65_534));
        assert!(text.len() > usize::from(u16::MAX));
        assert!(!text.is_char_boundary(usize::from(u16::MAX)));
        text
    }

    #[test]
    fn a_path_list_far_beyond_64_kib_decodes_whole_and_in_order() {
        let paths: Vec<String> = (0..5_000)
            .rev()
            .map(|i| format!("/fixture/Ärtist {i:04}/トラック – {i:04}.flac"))
            .collect();
        let payload = string_list_payload(&paths);
        assert!(payload.len() > 3 * usize::from(u16::MAX));
        let expected: Vec<PathBuf> = paths.iter().map(PathBuf::from).collect();
        for cmd_id in [15, 16] {
            match parse_binary_command(&encode_command(cmd_id, &payload)) {
                Ok(Some(BridgeCommand::Library(
                    BridgeLibraryCommand::ReplaceWithAlbum(parsed)
                    | BridgeLibraryCommand::AppendAlbum(parsed),
                ))) => assert_eq!(parsed, expected, "command {cmd_id}"),
                other => panic!("unexpected command: {other:?}"),
            }
        }
        assert!(matches!(
            parse_binary_command(&encode_command(47, &payload)),
            Ok(Some(BridgeCommand::Library(BridgeLibraryCommand::RefreshEditedPaths(parsed))))
                if parsed == expected
        ));
    }

    #[test]
    fn strings_past_the_old_length_limit_cross_the_bridge_whole_both_ways() {
        // Mirrored by BridgeClientTest::stringsPastTheOldLengthLimitCrossWhole.
        let text = string_past_the_old_length_limit();
        let mut payload = Vec::new();
        push_string(&mut payload, &text);
        assert_eq!(
            &payload[..4],
            &u32::try_from(text.len()).unwrap().to_le_bytes()
        );
        assert!(matches!(
            parse_binary_command(&encode_command(14, &payload)),
            Ok(Some(BridgeCommand::Library(BridgeLibraryCommand::PlayTrack(path))))
                if path.as_os_str() == text.as_str()
        ));

        // The UI gets the same string whole in an error packet.
        let packet = encode_failure_event(&text);
        assert_eq!(failure_message(&packet).as_deref(), Some(text.as_str()));
    }

    #[test]
    fn commands_over_the_bound_are_refused_with_a_message_the_ui_shows() {
        let (command_tx, command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let oversized = vec![0_u8; MAX_COMMAND_PAYLOAD_BYTES + 1];
        let parsed = parse_binary_command(&encode_command(15, &oversized));
        let message = parsed.clone().expect_err("over the bound");
        assert!(message.contains("too large"), "{message}");
        assert!(message.contains("8 MiB"), "{message}");
        assert!(!runtime.send_command(parsed));
        assert!(command_rx.try_recv().is_err(), "nothing reaches the bridge");
        let packet = runtime.pop_binary_event().expect("error event");
        let (_, _, mask) = parse_packet_header(&packet);
        assert_eq!(mask, SECTION_ERROR);
        let error = decode_error_section(&section(&packet, SECTION_ERROR).expect("error"));
        assert_eq!(error.category, ErrorCategory::System);
        assert_eq!(error.message, message);

        // A header that claims more than the bound is refused before the
        // payload is looked at.
        let mut header = encode_command(15, &[]);
        header[2..6].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(parse_binary_command(&header)
            .expect_err("claimed length")
            .contains("too large"));

        // A one-item list fills the bound exactly, including both lengths.
        let path = "p".repeat(MAX_COMMAND_PAYLOAD_BYTES - 8);
        let payload = string_list_payload(&[path]);
        assert_eq!(payload.len(), MAX_COMMAND_PAYLOAD_BYTES);
        assert!(parse_binary_command(&encode_command(16, &payload)).is_ok());
    }

    #[test]
    fn truncated_or_corrupt_lengths_are_refused_without_a_panic() {
        let payload = string_list_payload(&["/fixture/a.flac".to_string(), "é€😀".to_string()]);
        let command = encode_command(15, &payload);
        // Every cut of the command is refused: in the header, or because the
        // payload no longer matches its length.
        for len in 0..command.len() {
            assert!(
                parse_binary_command(&command[..len]).is_err(),
                "cut at {len}"
            );
        }
        // Every cut of the payload, framed with its own length, is refused
        // by the reader, also within a character.
        for len in 0..payload.len() {
            assert!(
                parse_binary_command(&encode_command(15, &payload[..len])).is_err(),
                "payload cut at {len}"
            );
        }
        let long = string_list_payload(&[string_past_the_old_length_limit()]);
        for len in [8, 4 + usize::from(u16::MAX), long.len() - 1] {
            assert!(parse_binary_command(&encode_command(15, &long[..len])).is_err());
        }

        // Counts and lengths the payload cannot hold allocate nothing.
        let mut huge_count = Vec::new();
        push_u32(&mut huge_count, u32::MAX);
        for cmd_id in [15, 16, 47, 63] {
            assert!(parse_binary_command(&encode_command(cmd_id, &huge_count)).is_err());
        }
        let mut huge_string = Vec::new();
        push_u32(&mut huge_string, 1);
        push_u32(&mut huge_string, u32::MAX);
        huge_string.extend_from_slice(b"short");
        assert!(parse_binary_command(&encode_command(15, &huge_string)).is_err());
        assert!(parse_binary_command(&encode_command(14, &huge_string[4..])).is_err());
    }

    #[test]
    fn relay_preparation_does_not_lock_ui_command_or_output_queues() {
        let (command_tx, command_rx) = crossbeam_channel::unbounded();
        let shared = FfiShared::new(
            FfiRuntime::new(command_tx, -1, -1),
            Arc::new(AtomicU64::new(0)),
            Arc::default(),
        );
        let mut encoder = FfiEncoder::default();
        let events = std::iter::once_with(|| {
            let mut runtime = shared
                .runtime
                .try_lock()
                .expect("UI can lock during encoding");
            assert!(runtime.send_command(parse_binary_command(&encode_command(1, &[]))));
            runtime.push_binary_event(encode_error_event(&"existing".into()));
            assert!(runtime.pop_binary_event().is_some());
            BridgeEvent::Snapshot(Box::new(sample_snapshot()))
        });
        prepare_and_publish(&shared, &mut encoder, events);
        assert!(command_rx.try_recv().is_ok());
        let mut runtime = shared.runtime.lock().expect("runtime");
        assert!(runtime.pop_binary_event().is_some());
        assert!(runtime.pop_analysis_frame().is_some());
    }

    fn window_layout_payload(
        geometry: Option<(i32, i32, u32, u32)>,
        maximized: bool,
        ratios: (f32, f32),
        mode: u8,
        (follow, locked): (bool, bool),
    ) -> Vec<u8> {
        let (x, y, width, height) = geometry.unwrap_or_default();
        let mut payload = vec![u8::from(geometry.is_some())];
        payload.extend_from_slice(&x.to_le_bytes());
        payload.extend_from_slice(&y.to_le_bytes());
        payload.extend_from_slice(&width.to_le_bytes());
        payload.extend_from_slice(&height.to_le_bytes());
        payload.push(u8::from(maximized));
        payload.extend_from_slice(&ratios.0.to_le_bytes());
        payload.extend_from_slice(&ratios.1.to_le_bytes());
        payload.push(mode);
        payload.push(u8::from(follow));
        payload.push(u8::from(locked));
        payload
    }

    fn parsed_window_layout(payload: &[u8]) -> Result<WindowLayout, String> {
        match parse_binary_command(&encode_command(71, payload))? {
            Some(BridgeCommand::Settings(BridgeSettingsCommand::SetWindowLayout(layout))) => {
                Ok(layout)
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parse_binary_command_reads_the_window_layout() {
        let layout = parsed_window_layout(&window_layout_payload(
            Some((-1920, 24, 1280, 720)),
            true,
            (0.3, 0.6),
            1,
            (false, true),
        ))
        .expect("parse");
        assert_eq!(
            layout,
            WindowLayout {
                geometry: Some(WindowGeometry {
                    x: -1920,
                    y: 24,
                    width: 1280,
                    height: 720
                }),
                maximized: true,
                sidebar_width_ratio: Some(0.3),
                queue_height_ratio: Some(0.6),
                visualization_mode: 1,
                follow_current_track: false,
                panes_locked: true,
            }
        );

        // Defaults and values out of range.
        let layout = parsed_window_layout(&window_layout_payload(
            Some((0, 0, 0, 720)),
            false,
            (-1.0, f32::NAN),
            9,
            (true, false),
        ))
        .expect("parse");
        assert_eq!(
            layout,
            WindowLayout {
                visualization_mode: 3,
                ..WindowLayout::default()
            }
        );
        let layout = parsed_window_layout(&window_layout_payload(
            None,
            false,
            (3.0, 0.0),
            0,
            (true, false),
        ))
        .expect("parse");
        assert_eq!(layout.geometry, None);
        assert_eq!(layout.sidebar_width_ratio, Some(0.95));
        assert_eq!(layout.queue_height_ratio, Some(0.05));

        // A payload of another length is refused.
        let mut long = window_layout_payload(None, false, (0.5, 0.5), 0, (true, false));
        long.push(0);
        assert!(parsed_window_layout(&long).is_err());
        assert!(parsed_window_layout(&long[..long.len() - 2]).is_err());
    }

    #[test]
    fn the_saved_window_layout_is_sent_once_the_bridge_starts() {
        let _config = crate::paths::TestConfigDir::new();
        let saved = WindowLayout {
            geometry: Some(WindowGeometry {
                x: -2560,
                y: 0,
                width: 1100,
                height: 700,
            }),
            maximized: true,
            sidebar_width_ratio: Some(0.25),
            queue_height_ratio: None,
            visualization_mode: 1,
            follow_current_track: false,
            panes_locked: true,
        };
        let saved_columns = QueueColumnWidths {
            artist: None,
            album: Some(260),
            length: Some(90),
        };
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            persisted_state_enabled: true,
            ..BridgeRuntimeOptions::default()
        });
        // Without a settings file: the default layout.
        let packet = ffi_wait_for_mask(handle, SECTION_WINDOW_LAYOUT, Duration::from_secs(5))
            .expect("the layout");
        let payload = section(&packet, SECTION_WINDOW_LAYOUT).expect("the layout section");
        let mut reader = BinaryReader::new(&payload);
        assert_eq!(
            read_window_layout(&mut reader).expect("read"),
            WindowLayout::default()
        );
        assert_eq!(
            read_queue_column_widths(&mut reader).expect("read the column widths"),
            QueueColumnWidths::default()
        );
        assert!(read_keyboard_shortcuts(&mut reader)
            .expect("read the shortcuts")
            .is_empty());
        reader.expect_done().expect("the whole section");
        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });

        let mut settings = super::super::BridgeSettings::default();
        config::load_settings_into(&mut settings).expect("load settings");
        settings.window = saved;
        settings.queue_columns.widths = saved_columns;
        let saved_shortcuts = KeyboardShortcuts::from_entries([
            ("play_pause".to_string(), "Ctrl+Alt+P".to_string()),
            ("stop".to_string(), String::new()),
        ])
        .expect("valid shortcuts");
        settings.keyboard_shortcuts = saved_shortcuts.clone();
        config::save_settings(&settings).expect("save the settings");
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            persisted_state_enabled: true,
            ..BridgeRuntimeOptions::default()
        });
        let packet = ffi_wait_for_mask(handle, SECTION_WINDOW_LAYOUT, Duration::from_secs(5))
            .expect("the layout");
        let payload = section(&packet, SECTION_WINDOW_LAYOUT).expect("the layout section");
        let mut reader = BinaryReader::new(&payload);
        assert_eq!(read_window_layout(&mut reader).expect("read"), saved);
        assert_eq!(
            read_queue_column_widths(&mut reader).expect("read the column widths"),
            saved_columns
        );
        assert_eq!(
            read_keyboard_shortcuts(&mut reader).expect("read the shortcuts"),
            saved_shortcuts
        );
        reader.expect_done().expect("the whole section");
        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    #[test]
    fn parse_binary_command_supports_settings_updates() {
        let mut payload = Vec::new();
        payload.extend_from_slice(&88.0f32.to_le_bytes());
        let cmd = parse_binary_command(&encode_command(27, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetDbRange(v)) => {
                assert!((v - 88.0).abs() < 0.001);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(28, &[1]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetLogScale(v)) => {
                assert!(v);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(29, &[1]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetShowFps(v)) => {
                assert!(v);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let mut payload = Vec::new();
        payload.extend_from_slice(&1i32.to_le_bytes());
        let cmd = parse_binary_command(&encode_command(30, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetLibrarySortMode(mode)) => {
                assert_eq!(mode, LibrarySortMode::Title);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(32, &[1]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetSpectrogramViewMode(mode)) => {
                assert_eq!(mode, SpectrogramViewMode::PerChannel);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(39, &[0]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetSystemMediaControlsEnabled(v)) => {
                assert!(!v);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(40, &[1]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetLastFmScrobblingEnabled(v)) => {
                assert!(v);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(44, &[1]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Settings(BridgeSettingsCommand::SetViewerFullscreenMode(mode)) => {
                assert_eq!(mode, ViewerFullscreenMode::WholeScreen);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(59, &[0]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::SetPreventDisplaySleepInFullscreen(
                false
            ))
        ));

        let cmd = parse_binary_command(&encode_command(41, &[]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::BeginLastFmAuth)
        ));

        let cmd = parse_binary_command(&encode_command(42, &[]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::CompleteLastFmAuth)
        ));

        let cmd = parse_binary_command(&encode_command(43, &[]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::DisconnectLastFm)
        ));

        let cmd = parse_binary_command(&encode_command(51, &[1]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::SetShowSpectrogramCrosshair(true))
        ));

        let cmd = parse_binary_command(&encode_command(52, &[0]))
            .expect("parse")
            .expect("command");
        assert!(matches!(
            cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::SetShowSpectrogramScale(false))
        ));
    }

    #[test]
    fn parse_spectrogram_activity_command() {
        for active in [false, true] {
            let command = parse_binary_command(&encode_command(64, &[u8::from(active)]))
                .unwrap()
                .unwrap();
            assert!(matches!(command, BridgeCommand::Analysis(
                BridgeAnalysisCommand::SetSpectrogramActive(value)) if value == active));
        }
        assert!(parse_binary_command(&encode_command(64, &[])).is_err());
    }

    #[test]
    fn parse_set_channel_buttons_visibility_command() {
        // A value past the largest, 2, is clamped to it.
        for value in [2, 99] {
            let cmd = parse_binary_command(&encode_command(55, &[value]))
                .expect("parse")
                .expect("command");
            assert!(matches!(
                cmd,
                BridgeCommand::Settings(BridgeSettingsCommand::SetChannelButtonsVisibility(2))
            ));
        }
    }

    #[test]
    fn parse_binary_command_supports_library_batch_commands() {
        let mut payload = Vec::new();
        push_u32(&mut payload, 2);
        push_string(&mut payload, "/music/a.flac");
        push_string(&mut payload, "/music/b.flac");

        let cmd = parse_binary_command(&encode_command(15, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceWithAlbum(paths)) => {
                assert_eq!(
                    paths,
                    vec![
                        PathBuf::from("/music/a.flac"),
                        PathBuf::from("/music/b.flac")
                    ]
                );
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parse_binary_command_supports_set_node_expanded() {
        let key = "artist|/music|Artist A";
        let mut payload = Vec::new();
        push_string(&mut payload, key);
        payload.push(1);

        let cmd = parse_binary_command(&encode_command(35, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::SetNodeExpanded {
                key: parsed,
                expanded,
            }) => {
                assert_eq!(parsed, key);
                assert!(expanded);
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parse_binary_command_supports_library_view_state_and_reveal() {
        let selection_key = "track|/music/Artist/Album/01.flac";
        let anchor_key = "album|/music|Artist|Album";
        let mut payload = Vec::new();
        push_string(&mut payload, selection_key);
        push_string(&mut payload, anchor_key);
        push_f32(&mut payload, 5.5);

        let cmd = parse_binary_command(&encode_command(60, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::SetViewState {
                selection_key: parsed_selection,
                anchor_key: parsed_anchor,
                anchor_offset,
            }) => {
                assert_eq!(parsed_selection, selection_key);
                assert_eq!(parsed_anchor, anchor_key);
                assert!((anchor_offset - 5.5).abs() < f32::EPSILON);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let path = "/music/Artist/Album/01.flac";
        let mut payload = Vec::new();
        push_string(&mut payload, path);
        let cmd = parse_binary_command(&encode_command(61, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::ShowTrackInLibrary(parsed)) => {
                assert_eq!(parsed, PathBuf::from(path));
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn search_protocol_carries_expansion_and_totals() {
        let mut payload = Vec::new();
        push_u32(&mut payload, 9);
        push_string(&mut payload, "blue");
        for limit in [0, 12, 500] {
            push_u32(&mut payload, limit);
        }
        assert!(matches!(
            parse_binary_command(&encode_command(36, &payload)).expect("parse"),
            Some(BridgeCommand::Library(
                BridgeLibraryCommand::SetSearchQuery {
                    seq: 9,
                    limits: [0, 12, 500],
                    ..
                }
            ))
        ));
        payload.pop();
        assert!(parse_binary_command(&encode_command(36, &payload)).is_err());
        payload.truncate(payload.len() - 7);
        assert!(
            parse_binary_command(&encode_command(36, &payload)).is_err(),
            "one limit is not three"
        );
        let bytes = encode_search_results_frame(&BridgeSearchResultsFrame {
            seq: 9,
            totals: [7, 12, 500],
            rows: Vec::new(),
            suggestion: "meridian".into(),
            refresh: true,
        });
        assert_eq!(&bytes[..8], &[b'S', 7, 0, 0, 9, 0, 0, 0]);
        assert_eq!(&bytes[8..12], &7u32.to_le_bytes());
        assert_eq!(&bytes[12..16], &12u32.to_le_bytes());
        assert_eq!(&bytes[16..20], &500u32.to_le_bytes());
        let mut suggestion = Vec::new();
        push_string(&mut suggestion, "meridian");
        suggestion.push(1);
        assert_eq!(
            &bytes[20..],
            suggestion.as_slice(),
            "the suggestion follows the totals, and the refresh flag it"
        );
        let row = crate::frontend_bridge::BridgeSearchResultRow {
            match_detail: "Comment: remaster".into(),
            row_type: BridgeSearchResultRowType::Track,
            score: 6.0,
            year: Some(1997),
            track_number: Some(1),
            count: 0,
            length_seconds: None,
            label: "Song".into(),
            artist: String::new(),
            album: String::new(),
            root_label: String::new(),
            genre: String::new(),
            cover_path: "/fixture/cover.jpg".into(),
            cover_stamp: 0x2122_2324_2526_2728,
            artist_key: String::new(),
            album_key: String::new(),
            section_key: String::new(),
            track_key: String::new(),
            track_path: "/fixture/song".into(),
        };
        let bytes = encode_search_results_frame(&BridgeSearchResultsFrame {
            seq: 9,
            totals: [0, 0, 1],
            rows: vec![row],
            suggestion: String::new(),
            refresh: false,
        });
        let mut suffix = Vec::new();
        push_string(&mut suffix, "Comment: remaster");
        assert!(bytes.ends_with(&suffix));
        let mut cover = Vec::new();
        push_string(&mut cover, "/fixture/cover.jpg");
        push_u64(&mut cover, 0x2122_2324_2526_2728);
        assert!(
            bytes.windows(cover.len()).any(|window| window == cover),
            "a row carries its cover stamp after its cover path"
        );
    }

    #[test]
    fn parse_binary_command_supports_set_search_query() {
        let query = "plain harbor";
        let mut payload = Vec::new();
        payload.extend_from_slice(&42u32.to_le_bytes());
        push_string(&mut payload, query);

        let cmd = parse_binary_command(&encode_command(36, &payload))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::SetSearchQuery {
                seq,
                query: q,
                limits,
            }) => {
                assert_eq!(limits, [0; 3]);
                assert_eq!(seq, 42);
                assert_eq!(q, query);
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parse_binary_command_supports_all_library_track_commands() {
        let cmd = parse_binary_command(&encode_command(37, &[]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::ReplaceAllTracks) => {}
            other => panic!("unexpected command: {other:?}"),
        }

        let cmd = parse_binary_command(&encode_command(38, &[]))
            .expect("parse")
            .expect("command");
        match cmd {
            BridgeCommand::Library(BridgeLibraryCommand::AppendAllTracks) => {}
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn playback_marker_commands_distinguish_clear_from_zero() {
        let mut payload = 9_u64.to_le_bytes().to_vec();
        assert!(matches!(
            parse_binary_command(&encode_command(104, &payload)),
            Ok(Some(BridgeCommand::Playback(
                BridgePlaybackCommand::SetPlaybackMarker {
                    track_token: 9,
                    position: None
                }
            )))
        ));
        assert!(parse_binary_command(&encode_command(104, &[0; 8])).is_err());
        for at in [f64::NAN, -1.0, f64::INFINITY, f64::MAX] {
            let mut bad = payload.clone();
            push_f64(&mut bad, at);
            assert!(parse_binary_command(&encode_command(104, &bad)).is_err());
        }
        push_f64(&mut payload, 0.0);
        assert!(matches!(
            parse_binary_command(&encode_command(104, &payload)),
            Ok(Some(BridgeCommand::Playback(
                BridgePlaybackCommand::SetPlaybackMarker {
                    track_token: 9,
                    position: Some(Duration::ZERO)
                }
            )))
        ));
        payload.push(0);
        assert!(parse_binary_command(&encode_command(104, &payload)).is_err());
    }

    #[test]
    fn scrub_commands_reject_bad_targets_rates_and_trailing_bytes() {
        let mut payload = 9_u64.to_le_bytes().to_vec();
        assert!(parse_binary_command(&encode_command(98, &payload)).is_ok());
        for speed in [f64::NAN, 1.01, -1.01, f64::INFINITY] {
            let mut bad = payload.clone();
            push_f64(&mut bad, speed);
            assert!(parse_binary_command(&encode_command(97, &bad)).is_err());
        }
        push_f64(&mut payload, -0.2);
        assert!(parse_binary_command(&encode_command(97, &payload)).is_ok());
        push_u64(&mut payload, 42);
        push_f64(&mut payload, 1.25);
        assert!(matches!(
            parse_binary_command(&encode_command(96, &payload)),
            Ok(Some(BridgeCommand::Playback(BridgePlaybackCommand::Scrub(
                crate::playback::ScrubCommand::Begin {
                    track_token: 42,
                    id: 9,
                    ..
                }
            ))))
        ));
        payload.push(0);
        assert!(parse_binary_command(&encode_command(96, &payload)).is_err());
    }

    #[test]
    fn parse_binary_command_rejects_invalid_seek() {
        // 2^64 s is the first value too large for a `Duration`.
        for seconds in [
            -1.0,
            f64::NAN,
            f64::INFINITY,
            f64::NEG_INFINITY,
            18_446_744_073_709_551_616.0,
            1e30,
            f64::MAX,
        ] {
            let err = parse_binary_command(&encode_command(7, &seconds.to_le_bytes()))
                .expect_err("seek accepted");
            assert!(
                err.contains("seek value must be finite, >= 0 and in range"),
                "{seconds}: {err}"
            );
        }
    }

    #[test]
    fn parse_binary_command_takes_seeks_up_to_the_largest_duration() {
        // 2^64 - 2048 s is the largest f64 below 2^64.
        for (seconds, expected) in [
            (0.0_f64, Duration::ZERO),
            (-0.0, Duration::ZERO),
            (12.5, Duration::from_millis(12_500)),
            (
                18_446_744_073_709_549_568.0,
                Duration::from_secs(u64::MAX - 2_047),
            ),
        ] {
            match parse_binary_command(&encode_command(7, &seconds.to_le_bytes())) {
                Ok(Some(BridgeCommand::Playback(BridgePlaybackCommand::Seek(position)))) => {
                    assert_eq!(position, expected, "{seconds}");
                }
                other => panic!("seek to {seconds} parsed as {other:?}"),
            }
        }
    }

    /// The section a relay that has no queue yet sends for `snapshot`.
    fn full_queue_section(snapshot: &BridgeSnapshot) -> Vec<u8> {
        queue_sections(&mut QueueRelay::default(), [snapshot]).expect("a queue section")
    }

    /// The section the relay sends for a batch of `snapshots`.
    fn queue_sections<'a>(
        relay: &mut QueueRelay,
        snapshots: impl IntoIterator<Item = &'a BridgeSnapshot>,
    ) -> Option<Vec<u8>> {
        let mut batch = None;
        let mut latest = None;
        for snapshot in snapshots {
            relay.apply(snapshot, &mut batch);
            latest = Some(snapshot);
        }
        Some(relay.section(batch?, latest?))
    }

    fn outside_track(title: &str) -> crate::library::IndexedTrack {
        crate::library::IndexedTrack {
            search_tags: crate::library::SearchTags::default(),
            title: title.to_string(),
            artist: "Outside Artist".to_string(),
            album: "Outside Album".to_string(),
            cover_path: "/outside/cover.jpg".to_string(),
            cover_stamp: 0,
            cover_read_at: crate::library::CoverReadAt::default(),
            genre: "Ambient".to_string(),
            year: Some(2024),
            track_no: Some(7),
            duration_secs: Some(245.0),
        }
    }

    /// A snapshot that carries `update`, which leaves the queue at
    /// `revision`.
    fn snapshot_with_update(update: QueueUpdate, revision: u64) -> BridgeSnapshot {
        let mut snapshot = sample_snapshot();
        snapshot.queue_revision = revision;
        snapshot.queue_update = Some(update);
        snapshot
    }

    fn edits(base_revision: u64, edits: Vec<QueueEdit>) -> QueueUpdate {
        QueueUpdate::Edits {
            base_revision,
            edits,
        }
    }

    fn paths(names: &[&str]) -> Vec<PathBuf> {
        names.iter().map(PathBuf::from).collect()
    }

    #[derive(Debug, PartialEq)]
    enum TestQueueOp {
        Insert(u32, Vec<String>),
        Remove(u32, u32),
        Move(u32, u32),
        Update(u32, String, String),
        MoveRows(u32, u32, u32),
    }

    /// A queue section as the UI decodes it. Rows are (title, path).
    #[derive(Debug, Default)]
    struct TestQueueSection {
        kind: u8,
        revision: u64,
        len: u32,
        selected: i32,
        selection_serial: u64,
        total_seconds: f64,
        unknown: u32,
        base_revision: u64,
        rows: Vec<(String, String)>,
        ops: Vec<TestQueueOp>,
    }

    fn read_queue_row(bytes: &[u8], offset: &mut usize) -> (String, String) {
        let title = read_string(bytes, offset);
        for _ in 0..3 {
            read_string(bytes, offset);
        }
        let _cover_stamp = read_u64(bytes, offset);
        read_string(bytes, offset);
        let _year = read_i32(bytes, offset);
        let _track = read_u16(bytes, offset);
        let _length = read_f32(bytes, offset);
        (title, read_string(bytes, offset))
    }

    fn decode_queue_section(section: &[u8]) -> TestQueueSection {
        let mut offset = 1;
        let mut decoded = TestQueueSection {
            kind: section[0],
            revision: read_u64(section, &mut offset),
            len: read_u32(section, &mut offset),
            selected: read_i32(section, &mut offset),
            selection_serial: read_u64(section, &mut offset),
            total_seconds: read_f64(section, &mut offset),
            unknown: read_u32(section, &mut offset),
            ..TestQueueSection::default()
        };
        match decoded.kind {
            QUEUE_FULL => {
                for _ in 0..decoded.len {
                    decoded.rows.push(read_queue_row(section, &mut offset));
                }
            }
            QUEUE_DELTA => {
                decoded.base_revision = read_u64(section, &mut offset);
                let count = read_u32(section, &mut offset);
                for _ in 0..count {
                    let op = section[offset];
                    offset += 1;
                    let first = read_u32(section, &mut offset);
                    decoded.ops.push(match op {
                        1 => {
                            let count = read_u32(section, &mut offset);
                            TestQueueOp::Insert(
                                first,
                                (0..count)
                                    .map(|_| read_queue_row(section, &mut offset).1)
                                    .collect(),
                            )
                        }
                        2 => TestQueueOp::Remove(first, read_u32(section, &mut offset)),
                        3 => TestQueueOp::Move(first, read_u32(section, &mut offset)),
                        4 => {
                            let (title, path) = read_queue_row(section, &mut offset);
                            TestQueueOp::Update(first, title, path)
                        }
                        5 => {
                            let count = read_u32(section, &mut offset);
                            TestQueueOp::MoveRows(first, count, read_u32(section, &mut offset))
                        }
                        other => panic!("unknown queue operation {other}"),
                    });
                }
            }
            kind => assert_eq!(kind, QUEUE_RESYNC),
        }
        assert_eq!(offset, section.len(), "the whole section is read");
        decoded
    }

    #[test]
    fn selection_updates_echo_the_serial_and_merge_to_the_newest() {
        let selection = |row, serial| {
            let mut snapshot = snapshot_with_update(edits(1, Vec::new()), 1);
            snapshot.selected_queue_index = Some(row);
            snapshot.queue_selection_serial = serial;
            snapshot
        };
        let mut relay = QueueRelay::default();
        let full = queue_sections(
            &mut relay,
            [&snapshot_with_update(
                QueueUpdate::Full(vec![PathBuf::from("/a"), PathBuf::from("/b")]),
                1,
            )],
        )
        .unwrap();

        let older = queue_sections(&mut relay, [&selection(0, 1)]).unwrap();
        let decoded = decode_queue_section(&older);
        assert_eq!(decoded.kind, QUEUE_DELTA);
        assert_eq!(decoded.base_revision, 1);
        assert_eq!(decoded.revision, 1);
        assert!(decoded.ops.is_empty());
        assert_eq!((decoded.selected, decoded.selection_serial), (0, 1));
        assert_eq!(&older[17..25], &1u64.to_le_bytes());

        // A snapshot that replaces one the UI has not taken answers for both.
        let newer = queue_sections(&mut relay, [&selection(1, 2)]).unwrap();
        let merged = decode_queue_section(&relay.merge(&newer, &older));
        assert_eq!(merged.kind, QUEUE_DELTA);
        assert_eq!((merged.selected, merged.selection_serial), (1, 2));
        let merged = decode_queue_section(&relay.merge(&newer, &full));
        assert_eq!(merged.kind, QUEUE_FULL);
        assert_eq!(merged.rows.len(), 2);
        assert_eq!((merged.selected, merged.selection_serial), (1, 2));
    }

    /// The UI's queue, which applies queue sections as the Qt client does.
    #[derive(Default)]
    struct TestUiQueue {
        revision: u64,
        paths: Vec<String>,
        resyncs: usize,
    }

    impl TestUiQueue {
        fn apply(&mut self, section: &[u8]) {
            let decoded = decode_queue_section(section);
            match decoded.kind {
                QUEUE_FULL => {
                    self.paths = decoded.rows.into_iter().map(|(_, path)| path).collect();
                }
                QUEUE_DELTA if decoded.base_revision == self.revision => {
                    for op in decoded.ops {
                        match op {
                            TestQueueOp::Insert(at, rows) => {
                                let at = usize_from_u32(at);
                                self.paths.splice(at..at, rows);
                            }
                            TestQueueOp::Remove(start, count) => {
                                let start = usize_from_u32(start);
                                self.paths.drain(start..start + usize_from_u32(count));
                            }
                            TestQueueOp::Move(from, to) => {
                                let path = self.paths.remove(usize_from_u32(from));
                                self.paths.insert(usize_from_u32(to), path);
                            }
                            TestQueueOp::Update(index, _, path) => {
                                self.paths[usize_from_u32(index)] = path;
                            }
                            TestQueueOp::MoveRows(from, count, to) => {
                                let from = usize_from_u32(from);
                                let moved: Vec<String> = self
                                    .paths
                                    .drain(from..from + usize_from_u32(count))
                                    .collect();
                                let to = usize_from_u32(to);
                                self.paths.splice(to..to, moved);
                            }
                        }
                    }
                }
                _ => {
                    self.resyncs += 1;
                    return;
                }
            }
            assert_eq!(self.paths.len(), usize_from_u32(decoded.len));
            self.revision = decoded.revision;
        }
    }

    fn path_strings(paths: &[PathBuf]) -> Vec<String> {
        paths
            .iter()
            .map(|path| path.to_string_lossy().into_owned())
            .collect()
    }

    #[test]
    fn queue_section_encodes_enriched_track_rows() {
        let encoded = full_queue_section(&sample_snapshot());

        assert_eq!(encoded[0], QUEUE_FULL);
        let mut offset = 1usize;
        assert_eq!(read_u64(&encoded, &mut offset), 1);
        assert_eq!(read_u32(&encoded, &mut offset), 1);
        assert_eq!(read_i32(&encoded, &mut offset), 0);
        assert_eq!(read_u64(&encoded, &mut offset), 9);
        assert!((read_f64(&encoded, &mut offset) - 180.0).abs() < 0.001);
        assert_eq!(read_u32(&encoded, &mut offset), 0);
        assert_eq!(read_string(&encoded, &mut offset), "Sample Track");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Artist");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Album");
        assert_eq!(read_string(&encoded, &mut offset), "/music/a.cover.png");
        assert_eq!(read_u64(&encoded, &mut offset), 0x1112_1314_1516_1718);
        assert_eq!(read_string(&encoded, &mut offset), "Rock");
        assert_eq!(read_i32(&encoded, &mut offset), 2020);
        assert_eq!(read_u16(&encoded, &mut offset), 1);
        assert!((read_f32(&encoded, &mut offset) - 180.0).abs() < 0.001);
        assert_eq!(read_string(&encoded, &mut offset), "/music/a.flac");
        assert_eq!(offset, encoded.len());
    }

    #[test]
    fn queue_section_uses_external_queue_details_when_library_misses() {
        let mut snapshot = snapshot_with_update(
            QueueUpdate::Full(paths(&["/outside/song.flac", "/outside/unknown.flac"])),
            1,
        );
        snapshot.library = Arc::new(LibrarySnapshot::default());
        Arc::make_mut(&mut snapshot.queue_details).insert(
            PathBuf::from("/outside/song.flac"),
            outside_track("Outside Song"),
        );

        let mut relay = QueueRelay::default();
        let section = decode_queue_section(&queue_sections(&mut relay, [&snapshot]).unwrap());
        assert_eq!(section.unknown, 1);
        assert!((section.total_seconds - 245.0).abs() < 0.001);
        let row = &relay.rows()[0];
        assert_eq!(row.title, "Outside Song");
        assert_eq!(row.artist, "Outside Artist");
        assert_eq!(row.album, "Outside Album");
        assert_eq!(row.cover_path, "/outside/cover.jpg");
        assert_eq!(row.genre, "Ambient");
        assert_eq!(row.year, Some(2024));
        assert_eq!(row.track_number, Some(7));
        assert_eq!(row.length_seconds, Some(245.0));
        // A file the bridge knows nothing about shows its name.
        assert_eq!(relay.rows()[1].title, "unknown.flac");
        assert_eq!(relay.rows()[1].length_seconds, None);
    }

    #[test]
    fn soundtrack_lengths_follow_duplicate_rows_through_moves_and_undo() {
        use super::super::{
            events::{process_metadata_event, process_playback_event},
            queue::handle_queue_command,
            BridgeState,
        };
        use crate::analysis::AnalysisEngine;
        use crate::metadata::{MetadataEvent, MetadataService, TrackMetadata};
        use crate::playback::{PlaybackEngine, PlaybackEvent};

        let (tx, _commands) = crossbeam_channel::unbounded();
        let playback = PlaybackEngine::from_command_sender(tx);
        let (events, _) = crossbeam_channel::unbounded();
        let path = PathBuf::from("/clip.mkv");
        let mut state = BridgeState {
            queue: vec![path.clone(); 5000],
            playback: PlaybackSnapshot {
                current: Some(path.clone()),
                track_token: 7,
                ..Default::default()
            },
            queue_details: Arc::new([(path, outside_track("Clip"))].into()),
            ..Default::default()
        };
        // Stopped on the third copy, which uses the default soundtrack.
        state.last_current_row = Some((state.queue_sync.revision(), 2));
        state.queue_sync.audio_lengths =
            Arc::new([(0, Duration::from_secs(3)), (1, Duration::from_secs(2))].into());
        let mut relay = QueueRelay::default();
        let mut check = |state: &mut BridgeState, kind, lengths: [f32; 3]| {
            // Metadata arriving after the move or undo must not clear the
            // override of the first copy with the same path.
            let metadata = TrackMetadata {
                video_token: Some(7),
                video_duration: Some(Duration::from_secs(245)),
                ..Default::default()
            };
            process_metadata_event(MetadataEvent::Loaded(Box::new(metadata)), state);
            let snapshot = state.snapshot(false);
            let section = decode_queue_section(&queue_sections(&mut relay, [&snapshot]).unwrap());
            state.queue_sync.mark_sent(None);
            assert_eq!(section.kind, kind);
            for (row, seconds) in relay.rows().iter().zip(lengths) {
                assert_eq!(row.length_seconds, Some(seconds));
            }
            assert!((section.total_seconds - (4998.0 * 245.0 + 5.0)).abs() < 0.001);
            assert_eq!(section.unknown, 0);
        };
        check(&mut state, QUEUE_FULL, [3.0, 2.0, 245.0]);
        // Both moves rotate the first three rows. Scattered moves further
        // down force the second update and its undo to send the whole queue.
        for kind in [QUEUE_DELTA, QUEUE_FULL] {
            let mut rows = vec![1, 2];
            if kind == QUEUE_FULL {
                rows.extend((5..5000).step_by(2));
            }
            let command = BridgeQueueCommand::MoveRows {
                rows,
                to: RowsMove::Up,
            };
            assert!(handle_queue_command(
                command, &mut state, &playback, &events
            ));
            check(&mut state, kind, [2.0, 245.0, 3.0]);
            let undo = BridgeQueueCommand::Undo(state.queue_undo.state().offer_id);
            assert!(handle_queue_command(undo, &mut state, &playback, &events));
            check(&mut state, kind, [3.0, 2.0, 245.0]);
        }

        // A report made while paused before the redo arrives after it.
        // Its old index cannot be followed through the journal reset.
        state.playback.state = PlaybackState::Paused;
        state.playback.current_queue_index = Some(2);
        state.last_current_row = None;
        state.playback.queue_commands = playback.queue_commands_sent();
        let report = PlaybackEvent::Snapshot(state.playback.clone());
        let redo = BridgeQueueCommand::Redo(state.queue_undo.state().redo_id);
        assert!(handle_queue_command(redo, &mut state, &playback, &events));
        let analysis = AnalysisEngine::from_command_sender(crossbeam_channel::unbounded().0);
        let (metadata, _) = MetadataService::new();
        process_playback_event(report, &analysis, &metadata, &events, &mut state);
        assert_eq!(state.playback.current_queue_index, None);
        check(&mut state, QUEUE_FULL, [2.0, 245.0, 3.0]);

        // A path alone does not identify a copy to carry across a reset.
        state.last_current_row = None;
        let undo = BridgeQueueCommand::Undo(state.queue_undo.state().offer_id);
        assert!(handle_queue_command(undo, &mut state, &playback, &events));
        assert_eq!(state.last_current_row, None);
    }

    /// A queued file whose tag lacks its title and artist shows its name
    /// and no artist, never a stand-in in English (#560).
    #[test]
    fn queue_row_of_a_file_whose_tag_lacks_its_title_shows_its_name() {
        let dir =
            std::env::temp_dir().join(format!("ferrous-ffi-missing-tags-{}", std::process::id()));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let path = dir.join("untitled take.wav");
        crate::metadata::write_tagged_test_wave(&path, None, None);
        let mut snapshot = snapshot_with_update(QueueUpdate::Full(vec![path.clone()]), 1);
        snapshot.library = Arc::new(LibrarySnapshot::default());
        Arc::make_mut(&mut snapshot.queue_details)
            .insert(path.clone(), crate::library::read_track_info(&path));

        let mut relay = QueueRelay::default();
        queue_sections(&mut relay, [&snapshot]).expect("a queue section");
        let row = &relay.rows()[0];
        assert_eq!(row.title, "untitled take");
        assert!(row.artist.is_empty(), "{:?}", row.artist);
        assert_eq!(row.album, "Fixture Album");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_refresh_sends_only_the_rows_whose_details_changed() {
        let queue = paths(&["/outside/song.flac", "/music/a.flac", "/outside/other.flac"]);
        let mut snapshot = snapshot_with_update(QueueUpdate::Full(queue), 1);
        Arc::make_mut(&mut snapshot.queue_details)
            .insert(PathBuf::from("/outside/song.flac"), outside_track("Before"));
        let mut relay = QueueRelay::default();
        let _ = queue_sections(&mut relay, [&snapshot]);

        Arc::make_mut(&mut snapshot.queue_details)
            .insert(PathBuf::from("/outside/song.flac"), outside_track("After"));
        snapshot.queue_revision = 2;
        snapshot.queue_update = Some(edits(1, vec![QueueEdit::Refresh]));
        let section = decode_queue_section(&queue_sections(&mut relay, [&snapshot]).unwrap());
        assert_eq!(section.kind, QUEUE_DELTA);
        assert_eq!((section.base_revision, section.revision), (1, 2));
        assert_eq!(
            section.ops,
            vec![TestQueueOp::Update(
                0,
                "After".to_string(),
                "/outside/song.flac".to_string()
            )]
        );

        // A refresh that changes nothing sends no rows.
        snapshot.queue_revision = 3;
        snapshot.queue_update = Some(edits(2, vec![QueueEdit::Refresh]));
        let section = decode_queue_section(&queue_sections(&mut relay, [&snapshot]).unwrap());
        assert_eq!(section.kind, QUEUE_DELTA);
        assert!(section.ops.is_empty());
        assert_eq!(section.revision, 3);
    }

    #[test]
    fn each_queue_edit_becomes_its_row_operations() {
        let start = paths(&["/0", "/1", "/2", "/3", "/4", "/5"]);
        let mut relay = QueueRelay::default();
        let mut ui = TestUiQueue::default();
        ui.apply(
            &queue_sections(
                &mut relay,
                [&snapshot_with_update(QueueUpdate::Full(start.clone()), 1)],
            )
            .unwrap(),
        );

        let edit_list = vec![
            QueueEdit::Insert {
                at: 2,
                paths: paths(&["/x", "/y"]),
            },
            // [0, 1, x, y, 2, 3, 4, 5]
            QueueEdit::Remove(vec![0, 3, 4, 7]),
            // [1, x, 3, 4]
            QueueEdit::Move { from: 0, to: 3 },
            // [x, 3, 4, 1]
            QueueEdit::SetPaths(vec![(1, PathBuf::from("/renamed"))]),
            // [x, renamed, 4, 1]
            QueueEdit::MoveRows {
                from: 1,
                count: 2,
                to: 2,
            },
            // [x, 1, renamed, 4]
        ];
        let snapshot = snapshot_with_update(edits(1, edit_list.clone()), 6);
        let section = queue_sections(&mut relay, [&snapshot]).unwrap();
        let decoded = decode_queue_section(&section);
        assert_eq!(
            decoded.ops,
            vec![
                TestQueueOp::Insert(2, vec!["/x".to_string(), "/y".to_string()]),
                // Last range first.
                TestQueueOp::Remove(7, 1),
                TestQueueOp::Remove(3, 2),
                TestQueueOp::Remove(0, 1),
                TestQueueOp::Move(0, 3),
                TestQueueOp::Update(1, "renamed".to_string(), "/renamed".to_string()),
                TestQueueOp::MoveRows(1, 2, 2),
            ]
        );
        ui.apply(&section);
        let mut expected = start;
        for edit in &edit_list {
            assert!(edit.apply_to(&mut expected));
        }
        assert_eq!(ui.paths, path_strings(&expected));
        assert_eq!(ui.paths, ["/x", "/1", "/renamed", "/4"]);
        assert_eq!(ui.revision, 6);
        assert_eq!(decoded.selected, 0);
    }

    #[test]
    fn an_edit_in_a_large_queue_sends_only_the_rows_it_changes() {
        let queue: Vec<PathBuf> = (0..10_000)
            .map(|index| PathBuf::from(format!("/outside/album/{index:05} track.flac")))
            .collect();
        let mut snapshot = snapshot_with_update(QueueUpdate::Full(queue.clone()), 1);
        snapshot.library = Arc::new(LibrarySnapshot::default());
        let mut relay = QueueRelay::default();
        let mut ui = TestUiQueue::default();
        let full = queue_sections(&mut relay, [&snapshot]).unwrap();
        ui.apply(&full);
        assert!(
            full.len() > 10_000 * 30,
            "the whole queue is {} bytes",
            full.len()
        );

        let mut expected = queue;
        let mut send = |snapshot: &mut BridgeSnapshot, edit: QueueEdit| {
            let base = snapshot.queue_revision;
            assert!(edit.apply_to(&mut expected));
            snapshot.queue_revision += 1;
            snapshot.queue_update = Some(edits(base, vec![edit]));
            let section = queue_sections(&mut relay, [&*snapshot]).unwrap();
            ui.apply(&section);
            assert_eq!(ui.paths, path_strings(&expected));
            let decoded = decode_queue_section(&section);
            assert_eq!(decoded.kind, QUEUE_DELTA);
            (section.len(), decoded.ops.len())
        };

        // The header, the operation count, and one operation of no rows.
        assert_eq!(send(&mut snapshot, QueueEdit::Remove(vec![5_000])), (58, 1));
        assert_eq!(
            send(&mut snapshot, QueueEdit::Move { from: 9_000, to: 2 }),
            (58, 1)
        );
        // One new row, and the details of one row.
        let (bytes, ops) = send(
            &mut snapshot,
            QueueEdit::Insert {
                at: 4_000,
                paths: paths(&["/outside/new.flac"]),
            },
        );
        assert_eq!(ops, 1);
        assert!(bytes < 150, "{bytes} bytes");
        Arc::make_mut(&mut snapshot.queue_details).insert(
            PathBuf::from("/outside/album/07777 track.flac"),
            outside_track("Tagged"),
        );
        let (bytes, ops) = send(&mut snapshot, QueueEdit::Refresh);
        assert_eq!(ops, 1);
        assert!(bytes < 200, "{bytes} bytes");
        let tagged = relay
            .rows()
            .iter()
            .find(|row| row.path.ends_with("07777 track.flac"))
            .expect("the tagged row");
        assert_eq!(tagged.title, "Tagged");
        assert_eq!(ui.resyncs, 0);
    }

    #[test]
    fn larger_changes_fall_back_to_the_whole_queue_and_lost_ones_to_a_resync() {
        let queue: Vec<PathBuf> = (0..1_000)
            .map(|index| PathBuf::from(format!("/outside/{index:04}.flac")))
            .collect();
        let mut snapshot = snapshot_with_update(QueueUpdate::Full(queue.clone()), 1);
        snapshot.library = Arc::new(LibrarySnapshot::default());
        let mut relay = QueueRelay::default();
        let mut ui = TestUiQueue::default();
        ui.apply(&queue_sections(&mut relay, [&snapshot]).unwrap());

        // In a small queue, updates to every row still travel as a delta.
        let small = paths(&["/outside/0000.flac", "/outside/0001.flac"]);
        let mut small_snapshot = snapshot_with_update(QueueUpdate::Full(small.clone()), 1);
        let mut small_relay = QueueRelay::default();
        let _ = queue_sections(&mut small_relay, [&small_snapshot]);
        for path in &small {
            Arc::make_mut(&mut small_snapshot.queue_details)
                .insert(path.clone(), outside_track("New"));
        }
        small_snapshot.queue_revision = 2;
        small_snapshot.queue_update = Some(edits(1, vec![QueueEdit::Refresh]));
        let section = queue_sections(&mut small_relay, [&small_snapshot]).unwrap();
        assert_eq!(decode_queue_section(&section).ops.len(), 2);

        // In a large one, the rows alone are smaller than updates to them.
        for path in &queue {
            Arc::make_mut(&mut snapshot.queue_details).insert(path.clone(), outside_track("New"));
        }
        snapshot.queue_revision = 2;
        snapshot.queue_update = Some(edits(1, vec![QueueEdit::Refresh]));
        let section = queue_sections(&mut relay, [&snapshot]).unwrap();
        assert_eq!(section[0], QUEUE_FULL);
        ui.apply(&section);
        assert_eq!(ui.revision, 2);

        // An edit that does not fit the rows, or does not follow them, loses
        // track of the queue until it comes whole again.
        for update in [
            edits(2, vec![QueueEdit::Remove(vec![1_000])]),
            edits(1, vec![QueueEdit::Remove(vec![0])]),
        ] {
            let lost = snapshot_with_update(update, 3);
            let section = queue_sections(&mut relay, [&lost]).unwrap();
            assert_eq!(section[0], QUEUE_RESYNC);
            ui.apply(&section);
            let after = snapshot_with_update(edits(3, vec![QueueEdit::Refresh]), 4);
            assert_eq!(
                queue_sections(&mut relay, [&after]).unwrap()[0],
                QUEUE_RESYNC
            );
            snapshot.queue_revision = 5;
            snapshot.queue_update = Some(QueueUpdate::Full(queue.clone()));
            let section = queue_sections(&mut relay, [&snapshot]).unwrap();
            assert_eq!(section[0], QUEUE_FULL);
            ui.apply(&section);
            assert_eq!(ui.revision, 5);
        }
        assert_eq!(ui.resyncs, 2);
    }

    #[test]
    fn snapshots_the_ui_has_not_taken_carry_every_queue_delta() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut ui = TestUiQueue::default();
        let take_queue = |runtime: &mut FfiRuntime, ui: &mut TestUiQueue| {
            let packets = pending_packets(runtime);
            assert_eq!(packets.len(), 1, "one snapshot waits");
            let queue = section(&packets[0], SECTION_QUEUE).expect("a queue section");
            ui.apply(&queue);
            decode_queue_section(&queue)
        };
        let publish = |runtime: &mut FfiRuntime, update, revision| {
            runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_update(
                update, revision,
            )))]);
        };
        publish(&mut runtime, QueueUpdate::Full(paths(&["/a", "/b"])), 1);
        assert_eq!(take_queue(&mut runtime, &mut ui).kind, QUEUE_FULL);

        // The UI stalls through three edits and a snapshot without one.
        publish(
            &mut runtime,
            edits(
                1,
                vec![QueueEdit::Insert {
                    at: 2,
                    paths: paths(&["/c"]),
                }],
            ),
            2,
        );
        publish(&mut runtime, edits(2, vec![QueueEdit::Remove(vec![0])]), 3);
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_without_queue(9)))]);
        publish(
            &mut runtime,
            edits(3, vec![QueueEdit::Move { from: 1, to: 0 }]),
            4,
        );
        let merged = take_queue(&mut runtime, &mut ui);
        assert_eq!(merged.kind, QUEUE_DELTA);
        assert_eq!((merged.base_revision, merged.revision), (1, 4));
        assert_eq!(merged.ops.len(), 3);
        assert_eq!(ui.paths, ["/c", "/b"]);

        // A whole queue waiting for the UI stays whole with the edits after it.
        publish(&mut runtime, QueueUpdate::Full(paths(&["/x", "/y"])), 5);
        publish(&mut runtime, edits(5, vec![QueueEdit::Remove(vec![0])]), 6);
        let merged = take_queue(&mut runtime, &mut ui);
        assert_eq!(merged.kind, QUEUE_FULL);
        assert_eq!(ui.paths, ["/y"]);
        assert_eq!((ui.revision, ui.resyncs), (6, 0));
    }

    #[test]
    fn metadata_section_encodes_genre_and_year() {
        let snapshot = sample_snapshot();
        let encoded = encode_metadata_section(&snapshot);

        let mut offset = 0usize;
        assert_eq!(read_string(&encoded, &mut offset), "/music/a.flac");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Track");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Artist");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Album");
        assert_eq!(read_string(&encoded, &mut offset), "Sample Album Artist");
        assert_eq!(read_string(&encoded, &mut offset), "Rock");
        assert_eq!(read_i32(&encoded, &mut offset), 2020);
        assert_eq!(read_u32(&encoded, &mut offset), 48_000);
        assert_eq!(read_u32(&encoded, &mut offset), 320);
        let channels = {
            let start = offset;
            let end = start + 2;
            offset = end;
            u16::from_le_bytes(encoded[start..end].try_into().expect("channels"))
        };
        assert_eq!(channels, 2);
        let bit_depth = {
            let start = offset;
            let end = start + 2;
            offset = end;
            u16::from_le_bytes(encoded[start..end].try_into().expect("bit depth"))
        };
        assert_eq!(bit_depth, 24);
        assert_eq!(read_string(&encoded, &mut offset), "FLAC");
        assert_eq!(read_u32(&encoded, &mut offset), 905);
        assert_eq!(read_string(&encoded, &mut offset), "/music/a.cover.png");
        assert_eq!(read_u64(&encoded, &mut offset), 0x0102_0304_0506_0708);
        assert_eq!(read_u32(&encoded, &mut offset), 3);
        assert_eq!(&encoded[offset..offset + 2], &2u16.to_le_bytes());
        offset += 2;
        assert_eq!(read_string(&encoded, &mut offset), "L");
        assert_eq!(read_string(&encoded, &mut offset), "R");
        // Then the tree rows that hold the track.
        assert_eq!(read_u16(&encoded, &mut offset), 2);
        assert_eq!(read_string(&encoded, &mut offset), "root|/music");
        assert_eq!(
            read_string(&encoded, &mut offset),
            "artist|/music|Sample Artist"
        );
        // Then the library's path for the track.
        assert_eq!(read_string(&encoded, &mut offset), "/library/a.flac");
        // Then the tracks on the album.
        assert_eq!(read_u32(&encoded, &mut offset), 8);
        // Then whether the cover has a cover's name: a.cover.png has not.
        assert_eq!(encoded[offset], 0);
        offset += 1;
        assert_eq!(offset, encoded.len());
    }

    // What artwork apply does to the folder's cover follows its name, which
    // the UI's Replace Album Art says: it overwrites cover.jpg, and adds a
    // cover file beside back.jpg.
    #[test]
    fn metadata_section_ends_with_whether_the_cover_has_a_cover_name() {
        let mut snapshot = sample_snapshot();
        for (path, named) in [
            (Some("/music/Cover.JPG"), 1u8),
            (Some("/music/folder.png"), 1),
            (Some("/music/back.jpg"), 0),
            (
                Some("/cache/ferrous/embedded_covers/0123456789abcdef.png"),
                0,
            ),
            (None, 0),
        ] {
            snapshot.metadata.cover_art_path = path.map(str::to_string);
            let encoded = encode_metadata_section(&snapshot);
            assert_eq!(encoded.last(), Some(&named), "{path:?}");
        }
    }

    #[test]
    fn metadata_section_encodes_an_unknown_track_total_as_zero() {
        let mut snapshot = sample_snapshot();
        snapshot.metadata.track_total = None;
        let encoded = encode_metadata_section(&snapshot);
        assert_eq!(
            &encoded[encoded.len() - 5..encoded.len() - 1],
            &0u32.to_le_bytes()
        );
        // Nor is a total below the number sent.
        snapshot.metadata.track_total = Some(2);
        let encoded = encode_metadata_section(&snapshot);
        assert_eq!(
            &encoded[encoded.len() - 5..encoded.len() - 1],
            &0u32.to_le_bytes()
        );
    }

    #[test]
    fn snapshot_packet_contract_has_expected_shape() {
        let snapshot = sample_snapshot();
        let packet = encode_binary_snapshot(&snapshot, Some(full_queue_section(&snapshot)));
        let (magic, total_len, mask) = parse_packet_header(&packet);
        assert_eq!(magic, SNAPSHOT_MAGIC);
        assert_eq!(usize_from_u32(total_len), packet.len());
        assert_ne!(mask & SECTION_PLAYBACK, 0);
        assert_ne!(mask & SECTION_QUEUE, 0);
        assert_ne!(mask & SECTION_LIBRARY_META, 0);
        assert_eq!(mask & _SECTION_LIBRARY_TREE_RESERVED, 0);
        assert_ne!(mask & SECTION_METADATA, 0);
        assert_ne!(mask & SECTION_SETTINGS, 0);
        assert_eq!(mask & SECTION_ERROR, 0);
        assert_eq!(mask & SECTION_STOPPED, 0);
    }

    /// A switch's command and the byte of the settings section that the
    /// UI reads it back from: (command, the switch's command, the switch,
    /// the byte's distance from the end of the section).
    type SwitchProtocol = (
        u16,
        fn(bool) -> BridgeSettingsCommand,
        fn(&mut super::super::BridgeSettings, bool),
        usize,
    );

    #[test]
    fn switch_setting_commands_and_snapshot_share_protocol() {
        let after_flags = SETTINGS_VOLUME_REQUESTS_BYTES + SETTINGS_NO_KEYBOARD_SHORTCUTS_BYTES;
        let switches: [SwitchProtocol; 10] = [
            // Followed by library watching and the queue's column widths.
            (
                65,
                BridgeSettingsCommand::SetShowLevelMeter,
                |settings, on| settings.display.show_level_meter = on,
                2 + SETTINGS_TAIL_BYTES,
            ),
            // Followed by the queue's column widths and the frequency cap.
            (
                67,
                BridgeSettingsCommand::SetLibraryWatchEnabled,
                |settings, on| settings.library_watch_enabled = on,
                1 + SETTINGS_TAIL_BYTES,
            ),
            // Followed by the scrobble progress indicator's setting, the
            // title strip's and the stretch's.
            (
                73,
                BridgeSettingsCommand::SetSpectrogramFrequencyCap,
                |settings, on| settings.display.spectrogram_frequency_cap = on,
                4 + after_flags,
            ),
            (
                75,
                BridgeSettingsCommand::SetLastFmShowScrobbleProgress,
                |settings, on| settings.integrations.lastfm_show_scrobble_progress = on,
                3 + after_flags,
            ),
            (
                76,
                BridgeSettingsCommand::SetShowFullscreenTitleStrip,
                |settings, on| settings.display.show_fullscreen_title_strip = on,
                2 + after_flags,
            ),
            // The last byte of the flags.
            (
                77,
                BridgeSettingsCommand::SetStretchShortTracks,
                |settings, on| settings.display.stretch_short_tracks = on,
                1 + after_flags,
            ),
            (
                87,
                BridgeSettingsCommand::SetLastFmNowPlayingShortTracks,
                |settings, on| settings.integrations.lastfm_now_playing_short_tracks = on,
                4 + SETTINGS_AUDIO_OUTPUT_BYTES,
            ),
            (
                88,
                BridgeSettingsCommand::SetLastFmSendScrobblesAtPlayEnd,
                |settings, on| settings.integrations.lastfm_send_scrobbles_at_play_end = on,
                3 + SETTINGS_AUDIO_OUTPUT_BYTES,
            ),
            (
                93,
                BridgeSettingsCommand::SetShowFrequencyLegend,
                |settings, on| settings.display.show_frequency_legend = on,
                2,
            ),
            (
                95,
                BridgeSettingsCommand::SetIncludeVideos,
                |settings, on| settings.include_videos = on,
                1,
            ),
        ];
        for (id, command, set, from_end) in switches {
            for on in [false, true] {
                let parsed = parse_binary_command(&encode_command(id, &[u8::from(on)]))
                    .expect("parse switch setting")
                    .expect("switch setting command");
                assert_eq!(
                    format!("{parsed:?}"),
                    format!("{:?}", BridgeCommand::Settings(command(on))),
                    "command {id}"
                );
                let mut snapshot = sample_snapshot();
                set(&mut snapshot.settings, on);
                let settings = encode_settings_section(&snapshot);
                assert_eq!(
                    settings[settings.len() - from_end],
                    u8::from(on),
                    "command {id}"
                );
            }
            assert!(parse_binary_command(&encode_command(id, &[])).is_err());
            assert!(parse_binary_command(&encode_command(id, &[1, 0])).is_err());
        }
    }

    /// The bytes of the queue's column widths and the generation of the
    /// latest ones the UI sent.
    const SETTINGS_QUEUE_COLUMNS_BYTES: usize = 10;

    /// The bytes of the count of volume requests the bridge took.
    const SETTINGS_VOLUME_REQUESTS_BYTES: usize = 8;

    /// The bytes of the ReplayGain settings and whether the status bar
    /// shows the gain.
    const SETTINGS_REPLAY_GAIN_BYTES: usize = 10;

    // Two Last.fm flags, audio output, the frequency legend and folder video import.
    const SETTINGS_AFTER_REPLAY_GAIN_BYTES: usize = 2 + SETTINGS_AUDIO_OUTPUT_BYTES + 2;
    // Two empty strings, the disconnect policy and an empty device list.
    const SETTINGS_AUDIO_OUTPUT_BYTES: usize = 13;

    /// The bytes of no changed keyboard shortcuts and their generation,
    /// then of the ReplayGain settings and those after them, which end the
    /// settings section.
    const SETTINGS_NO_KEYBOARD_SHORTCUTS_BYTES: usize =
        8 + SETTINGS_REPLAY_GAIN_BYTES + SETTINGS_AFTER_REPLAY_GAIN_BYTES;

    /// The bytes that end the settings section: the queue's column widths
    /// and their generation, then the spectrogram's frequency cap, whether
    /// the scrobble progress indicator is shown, whether a viewer over the
    /// whole screen shows its title strip, whether short tracks are
    /// stretched to the spectrogram's width, the volume requests taken, and
    /// the keyboard shortcuts, none here.
    const SETTINGS_TAIL_BYTES: usize = SETTINGS_QUEUE_COLUMNS_BYTES
        + 4
        + SETTINGS_VOLUME_REQUESTS_BYTES
        + SETTINGS_NO_KEYBOARD_SHORTCUTS_BYTES;

    #[test]
    fn scrobbling_pause_command_carries_its_flag() {
        for paused in [false, true] {
            let cmd = parse_binary_command(&encode_command(74, &[u8::from(paused)]))
                .expect("parse scrobbling pause")
                .expect("scrobbling pause command");
            assert!(matches!(cmd,
                BridgeCommand::Settings(BridgeSettingsCommand::SetLastFmScrobblingPaused(value))
                if value == paused));
        }
        assert!(parse_binary_command(&encode_command(74, &[])).is_err());
        assert!(parse_binary_command(&encode_command(74, &[1, 0])).is_err());
    }

    /// The widths, then the generation: command 72's payload, and the end
    /// of the settings section.
    fn queue_column_widths_payload(
        artist: u16,
        album: u16,
        length: u16,
        generation: u32,
    ) -> Vec<u8> {
        let mut payload = Vec::new();
        for width in [artist, album, length] {
            payload.extend_from_slice(&width.to_le_bytes());
        }
        payload.extend_from_slice(&generation.to_le_bytes());
        payload
    }

    #[test]
    fn queue_column_widths_command_and_snapshot_share_protocol() {
        let parsed = |payload: &[u8]| match parse_binary_command(&encode_command(72, payload)) {
            Ok(Some(BridgeCommand::Settings(BridgeSettingsCommand::SetQueueColumnWidths {
                widths,
                generation,
            }))) => Ok((widths, generation)),
            other => Err(format!("{other:?}")),
        };
        let widths = QueueColumnWidths {
            artist: Some(170),
            album: None,
            length: Some(76),
        };
        assert_eq!(
            parsed(&queue_column_widths_payload(170, 0, 76, 7)).expect("parse"),
            (widths, 7)
        );
        // Widths out of range are the defaults.
        assert_eq!(
            parsed(&queue_column_widths_payload(15, 4097, u16::MAX, u32::MAX)).expect("parse"),
            (QueueColumnWidths::default(), u32::MAX)
        );
        let short = queue_column_widths_payload(1, 2, 3, 4);
        assert!(parsed(&short[..short.len() - 1]).is_err());
        assert!(parsed(&short[..6]).is_err(), "without the generation");
        let mut long = queue_column_widths_payload(170, 190, 76, 1);
        long.push(0);
        assert!(parsed(&long).is_err());

        // The settings section ends with them, as the command lays them out,
        // with the generation of the latest request the bridge took.
        let mut snapshot = sample_snapshot();
        snapshot.settings.queue_columns.widths = widths;
        snapshot.queue_column_widths_generation = 9;
        snapshot
            .settings
            .queue_columns
            .other_entries
            .push("genre:90".to_string());
        let settings = encode_settings_section(&snapshot);
        let tail = &settings[settings.len() - SETTINGS_TAIL_BYTES
            ..settings.len()
                - 4
                - SETTINGS_VOLUME_REQUESTS_BYTES
                - SETTINGS_NO_KEYBOARD_SHORTCUTS_BYTES];
        assert_eq!(tail, queue_column_widths_payload(170, 0, 76, 9).as_slice());
        let mut reader = BinaryReader::new(tail);
        assert_eq!(read_queue_column_widths(&mut reader).expect("read"), widths);
        assert_eq!(reader.read_u32().expect("the generation"), 9);
        reader.expect_done().expect("the whole tail");
    }

    #[test]
    fn settings_section_has_the_volume_requests_taken_before_the_shortcuts() {
        for taken in [0, 1, 7, u64::MAX] {
            let mut snapshot = sample_snapshot();
            snapshot.volume_requests_taken = taken;
            let settings = encode_settings_section(&snapshot);
            let end = settings.len() - SETTINGS_NO_KEYBOARD_SHORTCUTS_BYTES;
            let mut reader =
                BinaryReader::new(&settings[end - SETTINGS_VOLUME_REQUESTS_BYTES..end]);
            assert_eq!(reader.read_u64().expect("the count"), taken);
            reader.expect_done().expect("the whole tail");
        }
    }

    /// Command 80's payload: the entries, then the generation.
    fn keyboard_shortcuts_payload(entries: &[(&str, &str)], generation: u32) -> Vec<u8> {
        let mut payload = Vec::new();
        push_u32(&mut payload, u32::try_from(entries.len()).expect("count"));
        for (id, sequences) in entries {
            push_string(&mut payload, id);
            push_string(&mut payload, sequences);
        }
        push_u32(&mut payload, generation);
        payload
    }

    #[test]
    fn keyboard_shortcuts_command_and_snapshot_share_protocol() {
        let parsed = |payload: &[u8]| match parse_binary_command(&encode_command(80, payload)) {
            Ok(Some(BridgeCommand::Settings(BridgeSettingsCommand::SetKeyboardShortcuts {
                shortcuts,
                generation,
            }))) => Ok((shortcuts, generation)),
            other => Err(format!("{other:?}")),
        };
        let entries = [("stop", ""), ("play_pause", "Media Play; Space")];
        let (shortcuts, generation) =
            parsed(&keyboard_shortcuts_payload(&entries, 7)).expect("parse");
        assert_eq!(generation, 7);
        assert_eq!(
            shortcuts.iter().collect::<Vec<_>>(),
            vec![("play_pause", "Media Play; Space"), ("stop", "")]
        );
        let (none, _) = parsed(&keyboard_shortcuts_payload(&[], u32::MAX)).expect("parse");
        assert!(none.is_empty());

        // At the bounds, and past them.
        let longest_id = "a".repeat(keyboard_shortcuts::MAX_ID_BYTES);
        let longest = "A".repeat(keyboard_shortcuts::MAX_SEQUENCES_BYTES);
        assert!(parsed(&keyboard_shortcuts_payload(&[(&longest_id, &longest)], 1)).is_ok());
        let too_long_id = format!("{longest_id}a");
        let too_long = format!("{longest}A");
        for bad in [
            (too_long_id.as_str(), ""),
            ("stop", too_long.as_str()),
            ("Stop", ""),
            ("", ""),
            ("stop", "Ctrl+A\nnext=Ctrl+B"),
            ("stop", " Space"),
        ] {
            assert!(
                parsed(&keyboard_shortcuts_payload(&[bad], 1)).is_err(),
                "{bad:?}"
            );
        }
        let ids: Vec<String> = (0..=keyboard_shortcuts::MAX_ENTRIES)
            .map(|index| format!("a{index}"))
            .collect();
        let most: Vec<(&str, &str)> = ids[..keyboard_shortcuts::MAX_ENTRIES]
            .iter()
            .map(|id| (id.as_str(), ""))
            .collect();
        assert_eq!(
            parsed(&keyboard_shortcuts_payload(&most, 1))
                .expect("the most")
                .0
                .len(),
            keyboard_shortcuts::MAX_ENTRIES
        );
        let too_many: Vec<(&str, &str)> = ids.iter().map(|id| (id.as_str(), "")).collect();
        assert!(parsed(&keyboard_shortcuts_payload(&too_many, 1)).is_err());
        let payload = keyboard_shortcuts_payload(&entries, 3);
        assert!(parsed(&payload[..payload.len() - 1]).is_err());
        let mut long = payload.clone();
        long.push(0);
        assert!(parsed(&long).is_err());
        // A count the payload cannot hold is refused before anything is
        // allocated for it.
        assert!(parsed(&[0xff, 0xff, 0xff, 0x7f, 0, 0, 0, 0]).is_err());

        // The settings section ends with them, as the command lays them
        // out, with the generation of the latest request the bridge took.
        let mut snapshot = sample_snapshot();
        snapshot.settings.keyboard_shortcuts = shortcuts;
        snapshot.keyboard_shortcuts_generation = 9;
        let settings = encode_settings_section(&snapshot);
        let settings = &settings
            [..settings.len() - SETTINGS_REPLAY_GAIN_BYTES - SETTINGS_AFTER_REPLAY_GAIN_BYTES];
        let tail =
            keyboard_shortcuts_payload(&[("play_pause", "Media Play; Space"), ("stop", "")], 9);
        assert!(settings.ends_with(&tail), "{settings:?}");
        let mut snapshot = sample_snapshot();
        snapshot.keyboard_shortcuts_generation = 2;
        let settings = encode_settings_section(&snapshot);
        assert!(settings
            [..settings.len() - SETTINGS_REPLAY_GAIN_BYTES - SETTINGS_AFTER_REPLAY_GAIN_BYTES]
            .ends_with(&keyboard_shortcuts_payload(&[], 2)));
    }

    #[test]
    fn audio_output_command_and_device_list_round_trip() {
        let mut snapshot = sample_snapshot();
        let dac = AudioDevice::new("usb.1".into(), "DAC".into()).unwrap();
        snapshot.audio_devices = Arc::from([dac.clone()]);
        for device in [Some(dac.clone()), None] {
            snapshot.settings.audio_output = AudioOutput {
                device,
                pause_on_disconnect: false,
            };
            let mut tail = Vec::new();
            push_audio_output(&mut tail, &snapshot);
            let settings = encode_settings_section(&snapshot);
            assert!(settings[..settings.len() - 2].ends_with(&tail));
            let mut list = Vec::new();
            push_u32(&mut list, 1);
            push_string(&mut list, &dac.id);
            push_string(&mut list, &dac.name);
            let payload = tail.strip_suffix(list.as_slice()).unwrap();
            let parse = |bytes| parse_binary_command(&encode_command(91, bytes));
            assert!(
                matches!(parse(payload).unwrap(), Some(BridgeCommand::Settings(
                BridgeSettingsCommand::SetAudioOutput(output))) if output == snapshot.settings.audio_output)
            );
            assert!(parse(&payload[..payload.len() - 1]).is_err());
            assert!(parse(&tail).is_err());
        }
    }

    /// Command 81's payload.
    fn replay_gain_payload(mode: u8, preamp_db: f32, untagged_db: f32) -> Vec<u8> {
        let mut payload = vec![mode];
        push_f32(&mut payload, preamp_db);
        push_f32(&mut payload, untagged_db);
        payload
    }

    #[test]
    fn replay_gain_commands_and_snapshot_share_protocol() {
        let parsed = |payload: &[u8]| parse_binary_command(&encode_command(81, payload));
        for (code, mode) in [
            (0, ReplayGainMode::Off),
            (1, ReplayGainMode::Track),
            (2, ReplayGainMode::Album),
            (3, ReplayGainMode::Auto),
        ] {
            let cmd = parsed(&replay_gain_payload(code, -2.5, 6.0))
                .expect("parse ReplayGain settings")
                .expect("a ReplayGain command");
            let BridgeCommand::Settings(BridgeSettingsCommand::SetReplayGain(settings)) = cmd
            else {
                panic!("{cmd:?}");
            };
            assert_eq!(
                settings,
                ReplayGainSettings {
                    mode,
                    preamp_db: -2.5,
                    untagged_db: 6.0,
                }
            );

            // The settings section ends with them, as the command lays them
            // out, then whether the status bar shows the gain, before the
            // bytes after them.
            for show in [false, true] {
                let mut snapshot = sample_snapshot();
                snapshot.settings.replay_gain = settings;
                snapshot.settings.show_replay_gain_in_status_bar = show;
                let section = encode_settings_section(&snapshot);
                let mut tail = replay_gain_payload(code, -2.5, 6.0);
                tail.push(u8::from(show));
                let end = section.len() - SETTINGS_AFTER_REPLAY_GAIN_BYTES;
                assert_eq!(&section[end - SETTINGS_REPLAY_GAIN_BYTES..end], tail);
            }
        }
        // Out of range, clamped; not a number, or an unknown mode, refused.
        let cmd = parsed(&replay_gain_payload(1, 40.0, -40.0))
            .unwrap()
            .unwrap();
        assert!(matches!(cmd,
            BridgeCommand::Settings(BridgeSettingsCommand::SetReplayGain(settings))
            if settings.preamp_db == 15.0 && settings.untagged_db == -15.0));
        assert!(parsed(&replay_gain_payload(1, f32::NAN, 0.0)).is_err());
        assert!(parsed(&replay_gain_payload(1, 0.0, f32::INFINITY)).is_err());
        assert!(parsed(&replay_gain_payload(4, 0.0, 0.0)).is_err());
        assert!(parsed(&replay_gain_payload(1, 0.0, 0.0)[..8]).is_err());
        let mut long = replay_gain_payload(1, 0.0, 0.0);
        long.push(0);
        assert!(parsed(&long).is_err());

        for show in [false, true] {
            let cmd = parse_binary_command(&encode_command(82, &[u8::from(show)]))
                .expect("parse status bar setting")
                .expect("status bar setting command");
            assert!(matches!(cmd,
                BridgeCommand::Settings(BridgeSettingsCommand::SetShowReplayGainInStatusBar(value))
                if value == show));
        }
        assert!(parse_binary_command(&encode_command(82, &[])).is_err());
    }

    #[test]
    fn stop_after_current_command_names_the_play() {
        let mut payload = 42_u64.to_le_bytes().to_vec();
        let parse = |bytes: &[u8]| parse_binary_command(&encode_command(89, bytes));
        assert!(parse(&payload).is_err());
        payload.push(1);
        assert!(matches!(
            parse(&payload),
            Ok(Some(BridgeCommand::Playback(
                BridgePlaybackCommand::SetStopAfterCurrent {
                    play_serial: 42,
                    enabled: true
                }
            )))
        ));
        payload[8] = 2;
        assert!(parse(&payload).is_err());
    }

    #[test]
    fn playback_section_reports_the_applied_replay_gain_and_its_track() {
        use crate::playback::{AppliedGain, GainSource};

        let mut snapshot = sample_snapshot();
        let none = encode_playback_section(&snapshot);
        let mut expected = vec![0];
        expected.extend([0; 12]);
        expected.extend([0, 0]);
        expected.extend([0; 8]);
        expected.push(0); // Stop after current
        assert!(none.ends_with(&expected), "{none:?}");

        for (auto, code) in [
            (None, 0),
            (Some(GainChoice::Track), 1),
            (Some(GainChoice::Album), 2),
        ] {
            snapshot.playback.replay_gain = Some(ReplayGainReport {
                applied: AppliedGain {
                    source: GainSource::TrackWithoutAlbum,
                    gain_db: -6.4,
                    preamp_db: 1.5,
                    applied_db: -4.9,
                    peak_limited: true,
                    linear: 0.57,
                    auto,
                },
                track_token: 7,
            });
            let section = encode_playback_section(&snapshot);
            assert_eq!(section.len(), none.len());
            let mut reader = BinaryReader::new(&section[section.len() - expected.len()..]);
            assert_eq!(reader.read_u8().unwrap(), 3);
            assert!((reader.read_f32().unwrap() + 6.4).abs() < 1e-6);
            assert!((reader.read_f32().unwrap() - 1.5).abs() < 1e-6);
            assert!((reader.read_f32().unwrap() + 4.9).abs() < 1e-6);
            assert_eq!(reader.read_u8().unwrap(), 1);
            assert_eq!(reader.read_u8().unwrap(), code, "{auto:?}");
            assert_eq!(reader.read_u64().unwrap(), 7);
            assert_eq!(reader.read_u8().unwrap(), 0);
            reader.expect_done().unwrap();
        }
    }

    #[test]
    fn library_meta_tells_whether_the_library_is_loaded_before_its_roots() {
        // The empty library the bridge starts with is not the user's: the
        // UI waits for this flag before it calls no roots a first run.
        let mut snapshot = sample_snapshot();
        snapshot.library = Arc::new(LibrarySnapshot::default());
        // Without a tree, the section ends with the roots.
        snapshot.pre_built_tree_bytes = None;
        for loaded in [false, true] {
            snapshot.library_status.loaded = loaded;
            let section = encode_library_meta_section(&snapshot);
            let mut tail = Vec::new();
            push_u8(&mut tail, u8::from(loaded));
            push_u16(&mut tail, 0);
            assert!(
                section.ends_with(&tail),
                "loaded={loaded}: the flag, then no roots"
            );
        }
    }

    #[test]
    fn library_roots_carry_why_they_are_not_watched_their_scan_problems_and_track_counts() {
        let mut snapshot = sample_snapshot();
        let mut library = (*snapshot.library).clone();
        library.roots = vec![
            crate::library::LibraryRoot {
                path: PathBuf::from("/music"),
                name: "Music".to_string(),
            },
            crate::library::LibraryRoot {
                path: PathBuf::from("/nas"),
                name: String::new(),
            },
        ];
        snapshot.library = Arc::new(library);
        snapshot.library_status.unwatched_roots = vec![crate::library::UnwatchedRoot {
            path: PathBuf::from("/nas"),
            reason: "it is on nfs4".to_string(),
            expected: true,
        }];
        snapshot.library_status.root_problems = vec![crate::library::RootProblem {
            path: PathBuf::from("/music"),
            problem: crate::library::LibraryError {
                diagnostic: "could not read 1 folder".into(),
                messages: vec![crate::library::ScanMessage::Unreadable {
                    root: "/music".into(),
                    count: 1,
                    first: "/music/a".into(),
                    reason: "denied".into(),
                }],
            },
        }];
        snapshot.pre_built_tree_bytes = None;
        snapshot.library_root_track_counts = Arc::new(std::collections::HashMap::from([(
            PathBuf::from("/music"),
            1234,
        )]));

        let section = encode_library_meta_section(&snapshot);

        let mut tail = Vec::new();
        push_u16(&mut tail, 2);
        for (path, name, reason, expected, problem, tracks) in [
            (
                "/music",
                "Music",
                "",
                false,
                "could not read 1 folder",
                1234,
            ),
            ("/nas", "", "it is on nfs4", true, "", 0),
        ] {
            push_string(&mut tail, path);
            push_string(&mut tail, name);
            push_string(&mut tail, reason);
            push_u8(&mut tail, u8::from(expected));
            push_string(&mut tail, problem);
            if !problem.is_empty() {
                push_string(
                    &mut tail,
                    r#"[{"code":"unreadable","root":"/music","count":1,"first":"/music/a","reason":"denied"}]"#,
                );
            }
            push_u32(&mut tail, tracks);
        }
        assert!(
            section.ends_with(&tail),
            "path, name, reason, whether expected, problem and track count per root"
        );
    }

    #[test]
    fn settings_section_encodes_system_media_controls_and_overlay_flags() {
        // The flags before the settings tail, as the packet carries them:
        // system media controls, fullscreen mode, display mode, crosshair,
        // scale, channel buttons, zoom, display sleep, level meter and
        // library watching, then the queue's column widths and the
        // frequency cap.
        let flags = |snapshot: &BridgeSnapshot| {
            let packet = encode_binary_snapshot(snapshot, Some(full_queue_section(snapshot)));
            let mut offset = 12usize;
            let playback_len = usize_from_u32(read_u32(&packet, &mut offset));
            offset += playback_len;
            let queue_len = usize_from_u32(read_u32(&packet, &mut offset));
            offset += queue_len;
            let library_len = usize_from_u32(read_u32(&packet, &mut offset));
            offset += library_len;
            let metadata_len = usize_from_u32(read_u32(&packet, &mut offset));
            offset += metadata_len;
            let settings_len = usize_from_u32(read_u32(&packet, &mut offset));
            let settings = &packet[offset..offset + settings_len];
            settings
                [settings.len() - 10 - SETTINGS_TAIL_BYTES..settings.len() - SETTINGS_TAIL_BYTES]
                .to_vec()
        };
        let mut snapshot = sample_snapshot();
        snapshot.settings.integrations.system_media_controls_enabled = false;
        snapshot.settings.viewer_fullscreen_mode = ViewerFullscreenMode::WholeScreen;
        snapshot
            .settings
            .display
            .prevent_display_sleep_in_fullscreen = false;
        assert_eq!(flags(&snapshot), [0, 1, 0, 0, 0, 1, 1, 0, 1, 1]);

        let mut snapshot = sample_snapshot();
        snapshot.settings.display.show_spectrogram_crosshair = true;
        snapshot.settings.display.show_spectrogram_scale = true;
        assert_eq!(flags(&snapshot)[3..], [1, 1, 1, 1, 1, 1, 1]);
    }

    /// The Last.fm section of `snapshot`'s packet.
    fn lastfm_section_of(snapshot: &BridgeSnapshot) -> Vec<u8> {
        let packet = encode_binary_snapshot(snapshot, Some(full_queue_section(snapshot)));
        section(&packet, SECTION_LASTFM).expect("the Last.fm section")
    }

    #[test]
    fn lastfm_section_encodes_runtime_state() {
        let snapshot = sample_snapshot();
        let lastfm = lastfm_section_of(&snapshot);
        let mut lastfm_offset = 0usize;
        assert_eq!(lastfm[lastfm_offset], 1);
        lastfm_offset += 1;
        assert_eq!(lastfm[lastfm_offset], 1);
        lastfm_offset += 1;
        assert_eq!(lastfm[lastfm_offset], 2);
        lastfm_offset += 1;
        // The scrobbles that wait, not every queued one.
        assert_eq!(read_u32(&lastfm, &mut lastfm_offset), 2);
        assert_eq!(read_string(&lastfm, &mut lastfm_offset), "tester");
        assert_eq!(
            read_lastfm_status(&lastfm, &mut lastfm_offset),
            SentLastFmStatus {
                kind: 7,
                text: "Artist".to_string(),
                title: "Title".to_string(),
                ..SentLastFmStatus::default()
            }
        );
        assert_eq!(read_string(&lastfm, &mut lastfm_offset), "");
        // Not paused, and nothing playing.
        assert_eq!(&lastfm[lastfm_offset..lastfm_offset + 3], &[0, 0, 0]);
        lastfm_offset += 3;
        assert_eq!(read_u32(&lastfm, &mut lastfm_offset), 0);
        assert_eq!(read_u32(&lastfm, &mut lastfm_offset), 0);
        assert_eq!(read_string(&lastfm, &mut lastfm_offset), "");
        // The scrobbles dropped unsent.
        assert_eq!(read_u32(&lastfm, &mut lastfm_offset), 4);
        assert_eq!(lastfm_offset, lastfm.len());
    }

    /// Last.fm's status as the section sends it.
    #[derive(Debug, Default, PartialEq, Eq)]
    struct SentLastFmStatus {
        kind: u8,
        failure: u8,
        code: i32,
        count: u32,
        delay_ms: u32,
        text: String,
        title: String,
        load_problem: u8,
        load_path: String,
        load_reason: String,
        save_failed: u8,
        save_path: String,
        save_reason: String,
    }

    fn read_lastfm_status(bytes: &[u8], offset: &mut usize) -> SentLastFmStatus {
        let read_u8 = |offset: &mut usize| {
            *offset += 1;
            bytes[*offset - 1]
        };
        let kind = read_u8(offset);
        let failure = read_u8(offset);
        let code = read_i32(bytes, offset);
        let count = read_u32(bytes, offset);
        let delay_ms = read_u32(bytes, offset);
        let text = read_string(bytes, offset);
        let title = read_string(bytes, offset);
        let load_problem = read_u8(offset);
        let load_path = read_string(bytes, offset);
        let load_reason = read_string(bytes, offset);
        let save_failed = read_u8(offset);
        let save_path = read_string(bytes, offset);
        let save_reason = read_string(bytes, offset);
        SentLastFmStatus {
            kind,
            failure,
            code,
            count,
            delay_ms,
            text,
            title,
            load_problem,
            load_path,
            load_reason,
            save_failed,
            save_path,
            save_reason,
        }
    }

    /// The status `lastfm` sends, read from the section of a snapshot
    /// with it.
    fn sent_lastfm_status(lastfm: crate::lastfm::RuntimeState) -> SentLastFmStatus {
        let mut snapshot = sample_snapshot();
        snapshot.lastfm = lastfm;
        let section = lastfm_section_of(&snapshot);
        // After the three flags, the waiting count and the user name.
        let mut offset = 3 + 4;
        let _ = read_string(&section, &mut offset);
        read_lastfm_status(&section, &mut offset)
    }

    #[test]
    fn lastfm_status_is_sent_as_its_kind_and_values() {
        use crate::lastfm::{IgnoredReason, RequestFailure, RuntimeState, Status};
        let status = |status: Status| RuntimeState {
            status,
            ..RuntimeState::default()
        };
        let text = |kind: u8, text: &str| SentLastFmStatus {
            kind,
            text: text.to_string(),
            ..SentLastFmStatus::default()
        };
        let failed = |kind: u8, failure: u8, code: i32, reason: &str| SentLastFmStatus {
            kind,
            failure,
            code,
            text: reason.to_string(),
            ..SentLastFmStatus::default()
        };
        let reason = |reason: &str| reason.to_string();
        let unreachable = || RequestFailure::Unreachable {
            reason: reason("timed out"),
        };
        let cases = [
            (Status::None, text(0, "")),
            (Status::NotConfigured, text(1, "")),
            (Status::NoPendingConnection, text(2, "")),
            (Status::SessionKeyMissing, text(3, "")),
            (
                Status::SessionKeyUnreadable {
                    reason: reason("keyring locked"),
                },
                text(4, "keyring locked"),
            ),
            (
                Status::SessionKeyUnreadable { reason: reason("") },
                text(4, ""),
            ),
            (
                Status::SessionKeyNotSaved {
                    reason: reason("no keyring"),
                },
                text(5, "no keyring"),
            ),
            (
                Status::SessionKeyNotRemoved {
                    reason: reason("keyring locked"),
                },
                text(6, "keyring locked"),
            ),
            (
                Status::NowPlaying {
                    artist: reason("Artist"),
                    title: reason("Title"),
                },
                SentLastFmStatus {
                    title: reason("Title"),
                    ..text(7, "Artist")
                },
            ),
            (
                Status::RequestFailed(unreachable()),
                failed(8, 1, 0, "timed out"),
            ),
            (
                Status::RequestFailed(RequestFailure::HttpError { status: 502 }),
                failed(8, 2, 502, ""),
            ),
            (
                Status::RequestFailed(RequestFailure::ApiError {
                    code: 10,
                    message: reason("Invalid API key"),
                }),
                failed(8, 3, 10, "Invalid API key"),
            ),
            (
                Status::RequestFailed(RequestFailure::InvalidReply),
                failed(8, 4, 0, ""),
            ),
            (
                Status::RequestFailed(RequestFailure::UnreadableReply {
                    status: 200,
                    reason: reason("connection closed"),
                }),
                failed(8, 5, 200, "connection closed"),
            ),
            // A code past an i32 is clamped.
            (
                Status::ScrobblesStayQueued(RequestFailure::ApiError {
                    code: i64::MAX,
                    message: reason("Odd"),
                }),
                failed(9, 3, i32::MAX, "Odd"),
            ),
            (
                Status::Retrying {
                    failure: unreachable(),
                    delay: Duration::from_secs(120),
                },
                SentLastFmStatus {
                    delay_ms: 120_000,
                    ..failed(10, 1, 0, "timed out")
                },
            ),
            // A delay past a u32 of ms is clamped.
            (
                Status::DailyLimitReached {
                    delay: Duration::from_secs(u64::from(u32::MAX)),
                },
                SentLastFmStatus {
                    delay_ms: u32::MAX,
                    ..text(11, "")
                },
            ),
            (Status::SessionExpired, text(12, "")),
            (Status::ScrobblesSent, text(13, "")),
            (
                Status::ScrobblesIgnored {
                    count: 2,
                    reason: IgnoredReason {
                        code: 1,
                        text: reason("Artist ignored"),
                    },
                },
                SentLastFmStatus {
                    code: 1,
                    count: 2,
                    ..text(14, "Artist ignored")
                },
            ),
        ];
        for (state, sent) in cases {
            assert_eq!(sent_lastfm_status(status(state.clone())), sent, "{state:?}");
        }
    }

    #[test]
    fn lastfm_queue_file_problems_are_sent_beside_the_status() {
        use crate::lastfm::{QueueLoadProblem, QueueSaveProblem, RuntimeState, Status};
        let sent = sent_lastfm_status(RuntimeState {
            status: Status::ScrobblesSent,
            queue_load_problem: Some(QueueLoadProblem::MovedAside {
                kept_as: PathBuf::from("/config/lastfm_queue.json.corrupt"),
            }),
            queue_save_problem: Some(QueueSaveProblem {
                path: PathBuf::from("/config/lastfm_queue.json"),
                reason: "Permission denied (os error 13)".to_string(),
            }),
            ..RuntimeState::default()
        });
        assert_eq!(
            sent,
            SentLastFmStatus {
                kind: 13,
                load_problem: 1,
                load_path: "/config/lastfm_queue.json.corrupt".to_string(),
                save_failed: 1,
                save_path: "/config/lastfm_queue.json".to_string(),
                save_reason: "Permission denied (os error 13)".to_string(),
                ..SentLastFmStatus::default()
            }
        );
        let sent = sent_lastfm_status(RuntimeState {
            queue_load_problem: Some(QueueLoadProblem::Unreadable {
                path: PathBuf::from("/config/lastfm_queue.json"),
                reason: "Is a directory (os error 21)".to_string(),
            }),
            ..RuntimeState::default()
        });
        assert_eq!(
            sent,
            SentLastFmStatus {
                load_problem: 2,
                load_path: "/config/lastfm_queue.json".to_string(),
                load_reason: "Is a directory (os error 21)".to_string(),
                ..SentLastFmStatus::default()
            }
        );
    }

    #[test]
    fn lastfm_status_kinds_are_the_ones_the_qt_decoder_knows() {
        use super::super::queue_undo::tests::enum_values;
        let header = include_str!("../../ui/src/BinaryBridgeCodec.h");
        for (qt_enum, prefix, rust_source, rust_enum) in [
            (
                "enum LastFmStatusKind : quint8 {",
                "LastFmStatus",
                include_str!("../lastfm/status.rs"),
                "pub enum StatusKind {",
            ),
            (
                "enum LastFmRequestFailure : quint8 {",
                "LastFmRequestFailure",
                include_str!("../lastfm/status.rs"),
                "pub enum RequestFailureKind {",
            ),
            (
                "enum LastFmQueueLoadProblem : quint8 {",
                "LastFmQueueLoad",
                include_str!("../lastfm/status.rs"),
                "pub enum QueueLoadProblemKind {",
            ),
        ] {
            let qt: Vec<(&str, u8)> = enum_values(header, qt_enum)
                .into_iter()
                .map(|(name, value)| (name.strip_prefix(prefix).expect("the prefix"), value))
                .collect();
            let rust = enum_values(rust_source, rust_enum);
            assert_eq!(qt, rust, "{qt_enum}");
            let (last, _) = rust.last().expect("the kinds");
            assert!(
                header.contains(&format!("{prefix}Last = {prefix}{last},")),
                "the decoder must accept {prefix}{last}"
            );
        }
    }

    #[test]
    fn lastfm_section_ends_with_the_pause_the_scrobble_indicator_and_the_dropped_count() {
        use super::super::{ScrobbleIndicator, ScrobbleIndicatorState, ScrobbleIneligibility};
        let cases = [
            (
                ScrobbleIndicatorState::Idle,
                ScrobbleIneligibility::None,
                0u8,
                0u8,
            ),
            (
                ScrobbleIndicatorState::Listening,
                ScrobbleIneligibility::None,
                1,
                0,
            ),
            (
                ScrobbleIndicatorState::Sending,
                ScrobbleIneligibility::None,
                2,
                0,
            ),
            (
                ScrobbleIndicatorState::Accepted,
                ScrobbleIneligibility::None,
                3,
                0,
            ),
            (
                ScrobbleIndicatorState::Failed,
                ScrobbleIneligibility::None,
                4,
                0,
            ),
            (
                ScrobbleIndicatorState::Waiting,
                ScrobbleIneligibility::None,
                5,
                0,
            ),
            (
                ScrobbleIndicatorState::Ineligible,
                ScrobbleIneligibility::TooShort,
                6,
                1,
            ),
            (
                ScrobbleIndicatorState::Ineligible,
                ScrobbleIneligibility::MissingTags,
                6,
                2,
            ),
            (
                ScrobbleIndicatorState::Ineligible,
                ScrobbleIneligibility::EndedEarly,
                6,
                3,
            ),
            (
                ScrobbleIndicatorState::Skipped,
                ScrobbleIneligibility::None,
                7,
                0,
            ),
            (
                ScrobbleIndicatorState::Queued,
                ScrobbleIneligibility::None,
                8,
                0,
            ),
        ];
        for (index, (state, ineligibility, state_code, reason_code)) in
            cases.into_iter().enumerate()
        {
            let mut snapshot = sample_snapshot();
            snapshot.lastfm_scrobbling_paused = index % 2 == 1;
            snapshot.scrobble_indicator = ScrobbleIndicator {
                state,
                ineligibility,
                listened_ms: 61_250 + u32::try_from(index).expect("small"),
                threshold_ms: 120_000,
                message: format!("message {index}"),
            };
            let lastfm = lastfm_section_of(&snapshot);
            let message = format!("message {index}");
            let tail_len = 1 + 1 + 1 + 4 + 4 + 4 + message.len() + 4;
            let mut offset = lastfm.len() - tail_len;
            assert_eq!(lastfm[offset], u8::from(index % 2 == 1), "{state:?}");
            assert_eq!(lastfm[offset + 1], state_code, "{state:?}");
            assert_eq!(lastfm[offset + 2], reason_code, "{state:?}");
            offset += 3;
            assert_eq!(
                read_u32(&lastfm, &mut offset),
                61_250 + u32::try_from(index).expect("small")
            );
            assert_eq!(read_u32(&lastfm, &mut offset), 120_000);
            assert_eq!(read_string(&lastfm, &mut offset), message);
            assert_eq!(read_u32(&lastfm, &mut offset), 4);
            assert_eq!(offset, lastfm.len());
        }
    }

    #[test]
    fn snapshot_packet_can_omit_queue_section() {
        let mut snapshot = sample_snapshot();
        snapshot.queue_update = None;

        let packet = encode_binary_snapshot(&snapshot, None);
        let (_, total_len, mask) = parse_packet_header(&packet);
        assert_eq!(usize_from_u32(total_len), packet.len());
        assert_ne!(mask & SECTION_PLAYBACK, 0);
        assert_eq!(mask & SECTION_QUEUE, 0);
        assert_ne!(mask & SECTION_METADATA, 0);
    }

    #[test]
    fn precomputed_spectrogram_frame_includes_generation() {
        let chunk = PrecomputedSpectrogramChunk {
            pair: None,
            track_token: 7,
            generation: 42,
            columns_u8: vec![1, 2, 3, 4],
            bins_per_column: 2,
            column_count: 2,
            channel_count: 1,
            start_column_index: 9,
            total_columns_estimate: 12,
            // 384 kHz zoomed out all the way: more than 16 bits.
            sample_rate_hz: 384_000,
            hop_size: 163_840,
            // Capped: 2 bins of an 8192-point spectrum, which its bin count
            // does not tell.
            fft_size: 8_192,
            coverage_seconds: 0.25,
            complete: false,
            buffer_reset: true,
            clear_history: true,
            // A centered session's reset: its columns go by their column.
            column_placement: ColumnPlacement::ByColumn,
            widget_width: 3_440,
            // More than 32 bits.
            track_frames: 5_000_000_000,
            end_column: 1_868,
            // A hand-over from the same file's play before: more than 32 bits.
            replaces_token: 6_000_000_001,
        };

        let frame = encode_precomputed_spectrogram_chunk(&chunk);
        let payload_len = u32::from_le_bytes(frame[0..4].try_into().expect("length prefix"));
        assert_eq!(payload_len, 74 + 4);

        let mut offset = 4usize;
        assert_eq!(frame[offset], PRECOMPUTED_SPECTROGRAM_MAGIC);
        offset += 1;
        assert_eq!(read_u64(&frame, &mut offset), 7);
        assert_eq!(read_u64(&frame, &mut offset), 42);
        assert_eq!(read_u16(&frame, &mut offset), 2);
        assert_eq!(read_u16(&frame, &mut offset), 2);
        assert_eq!(frame[offset], 1);
        offset += 1;
        assert_eq!(read_u32(&frame, &mut offset), 9);
        assert_eq!(read_u32(&frame, &mut offset), 12);
        assert_eq!(read_u32(&frame, &mut offset), 384_000);
        assert_eq!(read_u32(&frame, &mut offset), 163_840);
        assert!((read_f32(&frame, &mut offset) - 0.25).abs() < f32::EPSILON);
        assert_eq!(frame[offset], 0);
        assert_eq!(frame[offset + 1], 1);
        assert_eq!(frame[offset + 2], 1);
        offset += 3;
        assert_eq!(read_u32(&frame, &mut offset), 3_440);
        assert_eq!(read_u32(&frame, &mut offset), 8_192);
        assert_eq!(read_u64(&frame, &mut offset), 5_000_000_000);
        assert_eq!(read_u32(&frame, &mut offset), 1_868);
        assert_eq!(frame[offset], 1);
        offset += 1;
        assert_eq!(read_u64(&frame, &mut offset), 6_000_000_001);
        assert_eq!(offset, 4 + 74);
        // A session whose columns go in the order they come says so.
        let in_order = encode_precomputed_spectrogram_chunk(&PrecomputedSpectrogramChunk {
            column_placement: ColumnPlacement::InOrder,
            ..chunk.clone()
        });
        assert_eq!(in_order[4 + 65], 0);
        assert_eq!(&frame[offset..], chunk.columns_u8.as_slice());
    }

    fn test_precomputed_chunk(
        generation: u64,
        start_column_index: u32,
    ) -> PrecomputedSpectrogramChunk {
        PrecomputedSpectrogramChunk {
            pair: None,
            track_token: 7,
            generation,
            columns_u8: vec![u8::try_from(start_column_index % 251).expect("sample byte")],
            bins_per_column: 1,
            column_count: 1,
            channel_count: 1,
            start_column_index,
            total_columns_estimate: 512,
            sample_rate_hz: 48_000,
            hop_size: 1_024,
            fft_size: 0,
            coverage_seconds: f32::from(u16::try_from(start_column_index).unwrap_or(u16::MAX)),
            complete: false,
            buffer_reset: start_column_index == 0,
            clear_history: start_column_index == 0,
            column_placement: ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        }
    }

    fn decode_precomputed_generation_and_start(frame: &[u8]) -> (u64, u32) {
        let mut offset = 4usize;
        assert_eq!(frame[offset], PRECOMPUTED_SPECTROGRAM_MAGIC);
        offset += 1;
        let _track_token = read_u64(frame, &mut offset);
        let generation = read_u64(frame, &mut offset);
        let _bins_per_column = read_u16(frame, &mut offset);
        let _column_count = read_u16(frame, &mut offset);
        offset += 1; // channel_count
        let start_column_index = read_u32(frame, &mut offset);
        (generation, start_column_index)
    }

    #[cfg(unix)]
    fn spectral_shared() -> Arc<FfiShared> {
        let (commands, _) = crossbeam_channel::unbounded();
        Arc::new(FfiShared::new(
            FfiRuntime::new(commands, -1, -1),
            Arc::new(AtomicU64::new(1)),
            Arc::default(),
        ))
    }

    fn spectral_fixture(generation: u64, start: u32) -> AnalysisEvent {
        AnalysisEvent::PrecomputedSpectrogramChunk(PrecomputedSpectrogramChunk {
            pair: None,
            track_token: 1,
            generation,
            columns_u8: vec![127; 64 * 1_025 * 2],
            bins_per_column: 1_025,
            column_count: 64,
            channel_count: 2,
            start_column_index: start,
            total_columns_estimate: 20_000,
            sample_rate_hz: 48_000,
            hop_size: 1_024,
            fft_size: 2048,
            coverage_seconds: 1.0,
            complete: false,
            buffer_reset: start == 0,
            clear_history: start == 0,
            column_placement: ColumnPlacement::InOrder,
            widget_width: 0,
            track_frames: 0,
            end_column: 0,
            replaces_token: 0,
        })
    }

    #[test]
    fn spectral_relay_preserves_all_active_columns_under_byte_backpressure() {
        let shared = spectral_shared();
        let (tx, rx) = crossbeam_channel::bounded(4);
        let relay_shared = Arc::clone(&shared);
        let relay = thread::spawn(move || run_spectral_relay(&relay_shared, &rx));
        let (done_tx, done_rx) = crossbeam_channel::bounded(1);
        let producer = thread::spawn(move || {
            for index in 0..200 {
                tx.send(spectral_fixture(1, index * 64)).unwrap();
            }
            done_tx.send(()).unwrap();
        });
        let frame_size = 4 + 53 + 64 * 1_025 * 2;
        let deadline = Instant::now() + Duration::from_secs(2);
        while Instant::now() < deadline {
            let bytes = shared.runtime.lock().unwrap().pending_spectrogram_bytes;
            assert!(bytes <= MAX_PENDING_SPECTROGRAM_BYTES);
            if bytes + frame_size > MAX_PENDING_SPECTROGRAM_BYTES {
                break;
            }
            thread::sleep(Duration::from_millis(2));
        }
        assert!(
            done_rx.try_recv().is_err(),
            "producer must wait for the consumer"
        );
        for index in 0..200 {
            let deadline = Instant::now() + Duration::from_secs(2);
            let frame = loop {
                let mut runtime = shared.runtime.lock().unwrap();
                assert!(runtime.pending_spectrogram_bytes <= MAX_PENDING_SPECTROGRAM_BYTES);
                if let Some(frame) = runtime.pop_precomputed_spectrogram() {
                    break frame;
                }
                drop(runtime);
                assert!(Instant::now() < deadline);
                thread::sleep(Duration::from_millis(1));
            };
            shared.spectral_space.notify_one();
            assert_eq!(
                decode_precomputed_generation_and_start(&frame),
                (1, index * 64)
            );
        }
        producer.join().unwrap();
        relay.join().unwrap();
        assert_eq!(shared.runtime.lock().unwrap().pending_spectrogram_bytes, 0);
    }

    #[test]
    fn stalled_spectral_relay_allows_control_and_new_generation_without_a_consumer() {
        let shared = spectral_shared();
        shared
            .runtime
            .lock()
            .unwrap()
            .push_precomputed_frame(1, vec![0; MAX_PENDING_SPECTROGRAM_BYTES]);
        let (tx, rx) = crossbeam_channel::bounded(4);
        tx.send(spectral_fixture(1, 0)).unwrap();
        let relay_shared = Arc::clone(&shared);
        let relay = thread::spawn(move || run_spectral_relay(&relay_shared, &rx));
        let mut encoder = FfiEncoder::default();
        prepare_and_publish(
            &shared,
            &mut encoder,
            [BridgeEvent::Error("control remains responsive".into())],
        );
        assert!(shared.runtime.lock().unwrap().pop_binary_event().is_some());
        shared.spectral_generation.store(2, Ordering::Relaxed);
        shared.spectral_space.notify_all();
        tx.send(spectral_fixture(2, 64)).unwrap();
        let deadline = Instant::now() + Duration::from_secs(2);
        loop {
            let mut runtime = shared.runtime.lock().unwrap();
            if runtime.latest_precomputed_generation == 2
                && !runtime.pending_precomputed_spectrogram.is_empty()
            {
                let frame = runtime.pop_precomputed_spectrogram().unwrap();
                assert_eq!(decode_precomputed_generation_and_start(&frame), (2, 64));
                assert_eq!(runtime.pending_spectrogram_bytes, 0);
                break;
            }
            drop(runtime);
            assert!(Instant::now() < deadline);
            thread::sleep(Duration::from_millis(1));
        }
        shared.request_stop();
        relay.join().unwrap();
    }

    #[test]
    fn shutdown_releases_a_full_spectral_relay() {
        let shared = spectral_shared();
        shared
            .runtime
            .lock()
            .unwrap()
            .push_precomputed_frame(1, vec![0; MAX_PENDING_SPECTROGRAM_BYTES]);
        let (tx, rx) = crossbeam_channel::bounded(1);
        tx.send(spectral_fixture(1, 0)).unwrap();
        let relay_shared = Arc::clone(&shared);
        let relay = thread::spawn(move || run_spectral_relay(&relay_shared, &rx));
        shared.request_stop();
        relay.join().unwrap();
    }

    #[test]
    fn precomputed_queue_preserves_active_generation_prefix_when_full() {
        let mut runtime = test_runtime_with_wake_pipe();
        let stale_frames = MAX_PENDING_PRECOMPUTED_SPECTROGRAM;
        for start in 0..stale_frames {
            runtime.process_bridge_events(vec![BridgeEvent::PrecomputedSpectrogramChunk(
                test_precomputed_chunk(1, u32::try_from(start).expect("stale start")),
            )]);
        }

        const ACTIVE_EXTRA_FRAMES: usize = 6;
        let active_frames = MAX_PENDING_PRECOMPUTED_SPECTROGRAM + ACTIVE_EXTRA_FRAMES;
        for start in 0..active_frames {
            runtime.process_bridge_events(vec![BridgeEvent::PrecomputedSpectrogramChunk(
                test_precomputed_chunk(2, u32::try_from(start).expect("active start")),
            )]);
        }

        let mut active_starts = Vec::new();
        while let Some(frame) = runtime.pop_precomputed_spectrogram() {
            let (generation, start) = decode_precomputed_generation_and_start(&frame);
            if generation == 2 {
                active_starts.push(start);
            }
        }

        assert_eq!(
            active_starts.len(),
            active_frames,
            "the active spectrogram generation must be lossless"
        );
        assert_eq!(active_starts.first().copied(), Some(0));
        for (expected, actual) in active_starts.iter().copied().enumerate() {
            assert_eq!(actual, u32::try_from(expected).expect("expected start"));
        }

        runtime.close_wakeup_pipe();
    }

    #[test]
    fn analysis_delta_and_frame_include_changes() {
        let snapshot = sample_snapshot();
        let mut emit_state = AnalysisEmitState::default();
        let delta = compute_analysis_delta(&snapshot, &mut emit_state);
        assert!(delta.waveform_changed);
        let frame = encode_analysis_frame(&delta);
        assert!(!frame.is_empty());
        assert_eq!(frame[4], ANALYSIS_FRAME_MAGIC);
    }

    /// The sections of a packet, by bit, as the UI reads them.
    fn packet_sections(packet: &[u8]) -> Vec<(u16, Vec<u8>)> {
        let (magic, total_len, mask) = parse_packet_header(packet);
        assert_eq!(magic, SNAPSHOT_MAGIC);
        assert_eq!(usize_from_u32(total_len), packet.len());
        let mut offset = 12;
        let mut sections = Vec::new();
        for bit in (0..16).map(|shift| 1u16 << shift) {
            if mask & bit == 0 {
                continue;
            }
            let len = usize_from_u32(read_u32(packet, &mut offset));
            sections.push((bit, packet[offset..offset + len].to_vec()));
            offset += len;
        }
        assert_eq!(offset, packet.len());
        sections
    }

    fn section(packet: &[u8], bit: u16) -> Option<Vec<u8>> {
        packet_sections(packet)
            .into_iter()
            .find_map(|(section_bit, payload)| (section_bit == bit).then_some(payload))
    }

    /// The paths of the rows in a whole-queue section.
    fn queue_section_paths(section: &[u8]) -> Vec<String> {
        let decoded = decode_queue_section(section);
        assert_eq!(decoded.kind, QUEUE_FULL);
        decoded.rows.into_iter().map(|(_, path)| path).collect()
    }

    fn snapshot_with_queue(paths: &[&str], position_secs: u64) -> BridgeSnapshot {
        let mut snapshot = sample_snapshot();
        snapshot.queue_update = Some(QueueUpdate::Full(paths.iter().map(PathBuf::from).collect()));
        snapshot.playback.position = Duration::from_secs(position_secs);
        snapshot
    }

    fn snapshot_without_queue(position_secs: u64) -> BridgeSnapshot {
        let mut snapshot = snapshot_with_queue(&[], position_secs);
        snapshot.queue_update = None;
        snapshot
    }

    fn pending_packets(runtime: &mut FfiRuntime) -> Vec<Vec<u8>> {
        std::iter::from_fn(|| runtime.pop_binary_event()).collect()
    }

    /// A library tree frame's view state, then the tree's rows.
    struct DecodedTreeFrame {
        expanded_keys: Vec<String>,
        selection_key: String,
        anchor_key: String,
        anchor_offset: f32,
        reveal_generation: u32,
        rows: Vec<u8>,
    }

    fn decode_library_tree_frame(frame: &[u8]) -> DecodedTreeFrame {
        let mut offset = 0;
        let count = read_u16(frame, &mut offset);
        let expanded_keys = (0..count)
            .map(|_| read_string(frame, &mut offset))
            .collect();
        DecodedTreeFrame {
            expanded_keys,
            selection_key: read_string(frame, &mut offset),
            anchor_key: read_string(frame, &mut offset),
            anchor_offset: read_f32(frame, &mut offset),
            reveal_generation: read_u32(frame, &mut offset),
            rows: frame[offset..].to_vec(),
        }
    }

    /// A snapshot with the library tree `rows`, built with `expanded_keys`.
    fn snapshot_with_tree(rows: &[u8], expanded_keys: &[&str]) -> BridgeSnapshot {
        let mut snapshot = sample_snapshot();
        snapshot.pre_built_tree_bytes = Some(Arc::new(rows.to_vec()));
        snapshot.library_expanded_keys = expanded_keys.iter().map(ToString::to_string).collect();
        snapshot.library_view_selection_key = "album|/music|Sample Artist|Sample Album".to_string();
        snapshot.library_view_anchor_key = "artist|/music|Sample Artist".to_string();
        snapshot.library_view_anchor_offset = -6.5;
        snapshot.library_reveal_generation = 3;
        snapshot
    }

    /// The library sections that were open at the last close reach the UI
    /// with the first tree even when the UI, busy starting up, takes the
    /// snapshot that came with it only after the relay merged a later
    /// snapshot without a tree into it (#990): every section showed closed,
    /// and the first one the user opened brought them all back, and the
    /// saved place with them.
    #[test]
    fn a_library_tree_keeps_its_view_state_when_a_later_snapshot_merges_over_its_own() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let keys = [
            "album|/music|Sample Artist|Sample Album",
            "artist|/music|Sample Artist",
        ];
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_tree(
            &[1, 2, 3, 4, 5],
            &keys,
        )))]);
        // Playback moves on before the UI takes either: the snapshot has
        // no tree, and so no view state.
        let mut later = snapshot_without_queue(2);
        later.pre_built_tree_bytes = None;
        later.library_expanded_keys.clear();
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(later))]);

        let snapshots = pending_packets(&mut runtime);
        assert_eq!(snapshots.len(), 1, "the relay merged the two snapshots");
        let frame = runtime.pop_library_tree_frame().expect("the tree");
        assert!(runtime.pop_library_tree_frame().is_none());
        let decoded = decode_library_tree_frame(&frame.bytes);
        assert_eq!(decoded.expanded_keys, keys);
        assert_eq!(
            decoded.selection_key,
            "album|/music|Sample Artist|Sample Album"
        );
        assert_eq!(decoded.anchor_key, "artist|/music|Sample Artist");
        assert!((decoded.anchor_offset - -6.5).abs() < f32::EPSILON);
        assert_eq!(decoded.reveal_generation, 3);
        assert_eq!(decoded.rows, [1, 2, 3, 4, 5]);
    }

    /// Of the trees in one batch, the newest goes, with the view state it
    /// was built with, also when a snapshot without a tree follows it.
    #[test]
    fn the_newest_library_tree_of_a_batch_goes_with_its_own_view_state() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut later = snapshot_without_queue(2);
        later.pre_built_tree_bytes = None;
        later.library_expanded_keys.clear();
        runtime.process_bridge_events([
            BridgeEvent::Snapshot(Box::new(snapshot_with_tree(&[1], &["artist|/music|A"]))),
            BridgeEvent::Snapshot(Box::new(snapshot_with_tree(&[2, 2], &["artist|/music|B"]))),
            BridgeEvent::Snapshot(Box::new(later)),
        ]);

        let frame = runtime.pop_library_tree_frame().expect("the tree");
        assert!(runtime.pop_library_tree_frame().is_none());
        let decoded = decode_library_tree_frame(&frame.bytes);
        assert_eq!(decoded.expanded_keys, ["artist|/music|B"]);
        assert_eq!(decoded.rows, [2, 2]);
    }

    #[test]
    fn a_stalled_consumer_receives_the_latest_queue_and_every_error() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        // The UI stalls while the relay publishes far more batches than the
        // old queue of 12 held: the queue changes once early, then only
        // playback moves, with errors in between.
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_queue(
            &["/music/old.flac"],
            0,
        )))]);
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_queue(
            &["/music/a.flac", "/music/b.flac"],
            1,
        )))]);
        for second in 2..60 {
            let mut batch = vec![BridgeEvent::Snapshot(Box::new(snapshot_without_queue(
                second,
            )))];
            if second % 3 == 0 {
                batch.push(BridgeEvent::Error(format!("error {second}").into()));
            }
            runtime.process_bridge_events(batch);
        }
        runtime.process_bridge_events([BridgeEvent::StateSaved {
            request_id: 9,
            result: Ok(()),
        }]);

        let packets = pending_packets(&mut runtime);
        let errors: Vec<String> = packets
            .iter()
            .filter_map(|packet| section(packet, SECTION_ERROR))
            .map(|payload| decode_error_section(&payload).message)
            .collect();
        let expected: Vec<String> = (2..60)
            .filter(|second| second % 3 == 0)
            .map(|second| format!("error {second}"))
            .collect();
        assert_eq!(errors, expected);
        assert_eq!(
            packets
                .iter()
                .filter(|packet| section(packet, SECTION_STATE_SAVED).is_some())
                .count(),
            1
        );
        // One snapshot: the newest playback with the newest queue.
        let snapshots: Vec<&Vec<u8>> = packets
            .iter()
            .filter(|packet| section(packet, SECTION_PLAYBACK).is_some())
            .collect();
        assert_eq!(snapshots.len(), 1);
        let decoded = decode_binary_snapshot_for_test(snapshots[0]);
        assert!((decoded.playback_position - 59.0).abs() < f64::EPSILON);
        let queue = section(snapshots[0], SECTION_QUEUE).expect("the queue section");
        assert_eq!(
            queue_section_paths(&queue),
            ["/music/a.flac", "/music/b.flac"]
        );
        // The merged packet keeps every section of the newest snapshot.
        let bits: Vec<u16> = packet_sections(snapshots[0])
            .iter()
            .map(|(bit, _)| *bit)
            .collect();
        assert_eq!(
            bits,
            [
                SECTION_PLAYBACK,
                SECTION_QUEUE,
                SECTION_LIBRARY_META,
                SECTION_METADATA,
                SECTION_SETTINGS,
                SECTION_LASTFM,
                SECTION_QUEUE_UNDO,
                SECTION_PLAY_NEXT
            ]
        );
    }

    /// The revision and rows of a play-next section.
    fn play_next_section_rows(payload: &[u8]) -> (u64, Vec<usize>) {
        let revision = u64::from_le_bytes(payload[..8].try_into().expect("the revision"));
        let count = u32::from_le_bytes(payload[8..12].try_into().expect("the count"));
        let rows: Vec<usize> = payload[12..]
            .chunks_exact(4)
            .map(|row| usize_from_u32(u32::from_le_bytes(row.try_into().expect("a row"))))
            .collect();
        assert_eq!(rows.len(), usize_from_u32(count));
        (revision, rows)
    }

    #[test]
    fn the_marks_travel_with_every_queue_section_and_when_they_change() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut marks_sent = |snapshot: BridgeSnapshot| {
            runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot))]);
            let packets = pending_packets(&mut runtime);
            assert_eq!(packets.len(), 1);
            section(&packets[0], SECTION_PLAY_NEXT).map(|payload| play_next_section_rows(&payload))
        };
        let with_marks = |mut snapshot: BridgeSnapshot, rows: &[usize]| {
            snapshot.queue_revision = 7;
            snapshot.playback.play_next = rows.into();
            snapshot
        };
        let queue = || snapshot_with_queue(&["/music/a.flac", "/music/b.flac"], 0);
        // With the whole queue, also without marks, for the rows it sends.
        assert_eq!(marks_sent(with_marks(queue(), &[])), Some((7, vec![])));
        // Unchanged, without a queue section: none.
        assert_eq!(marks_sent(with_marks(snapshot_without_queue(1), &[])), None);
        // Changed: the marks, in the order they play.
        assert_eq!(
            marks_sent(with_marks(snapshot_without_queue(2), &[1, 0])),
            Some((7, vec![1, 0]))
        );
        assert_eq!(
            marks_sent(with_marks(snapshot_without_queue(3), &[1, 0])),
            None
        );
        // A queue section brings them again.
        assert_eq!(
            marks_sent(with_marks(queue(), &[1, 0])),
            Some((7, vec![1, 0]))
        );
    }

    #[test]
    fn a_newer_queue_replaces_the_one_waiting_for_the_ui() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_queue(
            &["/music/old.flac"],
            0,
        )))]);
        runtime
            .process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_queue(&[], 1)))]);

        let packets = pending_packets(&mut runtime);
        assert_eq!(packets.len(), 1);
        let queue = section(&packets[0], SECTION_QUEUE).expect("the queue section");
        assert!(queue_section_paths(&queue).is_empty());
        assert!(runtime.pop_binary_event().is_none());

        // Once the UI has taken a queue, a snapshot without one carries none.
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_without_queue(2)))]);
        let packets = pending_packets(&mut runtime);
        assert_eq!(packets.len(), 1);
        assert!(section(&packets[0], SECTION_QUEUE).is_none());
    }

    #[test]
    fn queue_rows_follow_a_new_library_at_the_old_ones_address() {
        let mut relay = QueueRelay::default();
        let mut snapshot = sample_snapshot();
        let _ = queue_sections(&mut relay, [&snapshot]);
        assert_eq!(relay.rows()[0].title, "Sample Track");

        // The bridge replaces its library once the relay has let go of the
        // old one, and the allocator may build the new one at the old
        // address. Editing the library in place stands in for that: it
        // keeps the address whenever nothing else holds the library.
        let address = Arc::as_ptr(&snapshot.library).addr();
        Arc::make_mut(&mut Arc::make_mut(&mut snapshot.library).tracks[0]).title =
            "Renamed Track".to_string();
        snapshot.queue_revision = 2;
        snapshot.queue_update = Some(edits(1, vec![QueueEdit::Refresh]));
        let section = decode_queue_section(&queue_sections(&mut relay, [&snapshot]).unwrap());
        assert_eq!(
            section.ops,
            vec![TestQueueOp::Update(
                0,
                "Renamed Track".to_string(),
                "/music/a.flac".to_string()
            )]
        );
        // The relay holds the old library, so the new one cannot reuse it.
        assert_ne!(Arc::as_ptr(&snapshot.library).addr(), address);
    }

    #[test]
    fn snapshots_with_an_unchanged_waveform_send_no_analysis_frame() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut analysing = snapshot_without_queue(0);
        analysing.analysis.waveform_complete = false;
        for _ in 0..3 {
            runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(analysing.clone()))]);
        }
        let frame = runtime.pop_analysis_frame().expect("a frame for the peaks");
        assert_ne!(frame[9] & ANALYSIS_FLAG_WAVEFORM, 0);
        assert!(runtime.pop_analysis_frame().is_none());

        // A complete waveform used to be sent with every snapshot, for the
        // UI to discard by its repeated sequence number.
        for second in 1..5 {
            runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(
                snapshot_without_queue(second),
            ))]);
        }
        let frame = runtime
            .pop_analysis_frame()
            .expect("a frame for the change");
        // Only the flag changed: the frame says so without the peaks.
        assert_eq!(
            frame[9] & (ANALYSIS_FLAG_WAVEFORM | ANALYSIS_FLAG_WAVEFORM_COMPLETE),
            ANALYSIS_FLAG_WAVEFORM_COMPLETE
        );
        assert!(runtime.pop_analysis_frame().is_none());
    }

    fn packets_encoded() -> usize {
        PACKETS_ENCODED.with(std::cell::Cell::get)
    }

    #[test]
    fn a_whole_and_empty_overview_clears_the_peaks_of_the_track_before() {
        // The overview of a file its decoders cannot read ends whole and
        // empty (#776): its frame carries no peaks, with the flag that the
        // peaks changed, so that the UI does not draw the track before's
        // across it.
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut before = snapshot_without_queue(0);
        before.analysis.track_token = 7;
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(before.clone()))]);
        let frame = runtime.pop_analysis_frame().expect("a frame for the peaks");
        assert_ne!(frame[9] & ANALYSIS_FLAG_WAVEFORM, 0);
        assert_ne!(u16::from_le_bytes([frame[10], frame[11]]), 0);

        // The next track, before its overview: the UI keeps the peaks.
        let mut next = before;
        next.analysis.waveform_peaks.clear();
        next.analysis.waveform_coverage_seconds = 0.0;
        next.analysis.waveform_complete = false;
        next.analysis.track_token = 8;
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(next.clone()))]);
        let frame = runtime
            .pop_analysis_frame()
            .expect("a frame for the change");
        assert_eq!(frame[9], 0);

        next.analysis.waveform_complete = true;
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(next))]);
        let frame = runtime
            .pop_analysis_frame()
            .expect("a frame for the overview");
        assert_eq!(
            frame[9],
            ANALYSIS_FLAG_WAVEFORM | ANALYSIS_FLAG_WAVEFORM_COMPLETE
        );
        assert_eq!(u16::from_le_bytes([frame[10], frame[11]]), 0);
        assert_eq!(frame.len(), 4 + ANALYSIS_FRAME_HEADER);
        assert!(runtime.pop_analysis_frame().is_none());
    }

    #[test]
    fn a_cut_off_file_is_flagged_and_a_track_change_clears_it() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let mut cut = snapshot_without_queue(0);
        cut.analysis.waveform_complete = false;
        cut.analysis.waveform_ends_early = true;
        cut.analysis.waveform_coverage_seconds = 242.0;
        cut.analysis.track_token = 7;
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(cut.clone()))]);
        let frame = runtime.pop_analysis_frame().expect("a frame for the cut");
        assert_ne!(frame[9] & ANALYSIS_FLAG_WAVEFORM_ENDS_EARLY, 0);
        // The track the cut is of, after the header's other fields.
        let token = |frame: &[u8]| u64::from_le_bytes(frame[25..33].try_into().expect("token"));
        assert_eq!(token(&frame), 7);
        assert_eq!(frame[9] & ANALYSIS_FLAG_WAVEFORM_COMPLETE, 0);
        assert_eq!(
            u32::from_le_bytes(frame[12..16].try_into().expect("coverage")),
            242_000
        );

        // The next track has no waveform yet: a frame without flags clears
        // the cut, though it carries no peaks.
        let mut next = cut;
        next.analysis.waveform_peaks.clear();
        next.analysis.waveform_ends_early = false;
        next.analysis.waveform_coverage_seconds = 0.0;
        next.analysis.track_token = 8;
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(next))]);
        let frame = runtime
            .pop_analysis_frame()
            .expect("a frame for the change");
        assert_eq!(frame[9], 0);
        assert_eq!(token(&frame), 8);
        assert!(runtime.pop_analysis_frame().is_none());
    }

    #[test]
    fn the_ui_pop_hands_over_finished_packets() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        // A queue waits for the UI when newer snapshots arrive, so each is
        // merged with it, along with errors and a save's answer.
        runtime.process_bridge_events([BridgeEvent::Snapshot(Box::new(snapshot_with_queue(
            &["/music/a.flac"],
            0,
        )))]);
        for second in 1..4 {
            runtime.process_bridge_events([
                BridgeEvent::Snapshot(Box::new(snapshot_without_queue(second))),
                BridgeEvent::Error(format!("error {second}").into()),
            ]);
        }
        runtime.process_bridge_events([BridgeEvent::StateSaved {
            request_id: 1,
            result: Ok(()),
        }]);

        let encoded = packets_encoded();
        let packets = pending_packets(&mut runtime);
        assert_eq!(packets_encoded(), encoded, "the pop built a packet");
        assert_eq!(packets.len(), 5);
        let snapshot = packets
            .iter()
            .find(|packet| section(packet, SECTION_PLAYBACK).is_some())
            .expect("the snapshot");
        let queue = section(snapshot, SECTION_QUEUE).expect("the queue section");
        assert_eq!(queue_section_paths(&queue), ["/music/a.flac"]);
    }

    #[test]
    fn the_relay_merges_snapshots_without_holding_the_ui_lock() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let shared = FfiShared::new(
            FfiRuntime::new(command_tx, -1, -1),
            Arc::new(AtomicU64::new(0)),
            Arc::default(),
        );
        let mut encoder = FfiEncoder::default();
        prepare_and_publish(
            &shared,
            &mut encoder,
            [BridgeEvent::Snapshot(Box::new(snapshot_with_queue(
                &["/music/a.flac"],
                0,
            )))],
        );
        let before_merge = packets_encoded();
        prepare_and_publish(
            &shared,
            &mut encoder,
            [BridgeEvent::Snapshot(Box::new(snapshot_without_queue(1)))],
        );
        // The relay built the merged packet, on its own thread here.
        assert_eq!(packets_encoded(), before_merge + 1);

        let before_pop = packets_encoded();
        let packets = pending_packets(&mut shared.lock_runtime());
        assert_eq!(packets_encoded(), before_pop);
        assert_eq!(packets.len(), 1);
        let decoded = decode_binary_snapshot_for_test(&packets[0]);
        assert!((decoded.playback_position - 1.0).abs() < f64::EPSILON);
        let queue = section(&packets[0], SECTION_QUEUE).expect("the queue section");
        assert_eq!(queue_section_paths(&queue), ["/music/a.flac"]);
    }

    fn error_message(packet: &[u8]) -> Option<String> {
        section(packet, SECTION_ERROR).map(|payload| decode_error_section(&payload).message)
    }

    #[test]
    fn errors_past_the_bound_give_way_to_a_count_of_earlier_ones() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let total = MAX_PENDING_ERRORS + 5;
        for index in 0..total {
            runtime.process_bridge_events([BridgeEvent::Error(format!("error {index}").into())]);
            // Save answers are never collapsed.
            runtime.process_bridge_events([BridgeEvent::StateSaved {
                request_id: u32::try_from(index).expect("small index"),
                result: Ok(()),
            }]);
        }
        // An error the UI's own command caused counts too.
        assert!(!runtime.send_command(Err("bad command".to_string())));

        let packets = pending_packets(&mut runtime);
        let errors: Vec<String> = packets.iter().filter_map(|p| error_message(p)).collect();
        let mut expected = vec!["6 earlier errors were not shown.".to_string()];
        expected.extend((6..total).map(|index| format!("error {index}")));
        expected.push("bad command".to_string());
        assert_eq!(errors, expected);
        let answers: Vec<u32> = packets
            .iter()
            .filter_map(|packet| section(packet, SECTION_STATE_SAVED))
            .map(|payload| read_u32(&payload, &mut 0))
            .collect();
        let expected_answers: Vec<u32> = (0..u32::try_from(total).expect("small total")).collect();
        assert_eq!(answers, expected_answers);
        // The UI never sees those that gave way, so they are logged here,
        // once each; the rest the UI logs as it shows them.
        assert_eq!(
            crate::frontend_bridge::test_log::lines_containing("[ferrous] [system] error: error "),
            (0..6)
                .map(|index| format!("[ferrous] [system] error: error {index}"))
                .collect::<Vec<_>>()
        );

        // Once the UI has caught up, errors are shown one by one again.
        runtime.process_bridge_events([BridgeEvent::Error("later".to_string().into())]);
        let packets = pending_packets(&mut runtime);
        assert_eq!(packets.len(), 1);
        assert_eq!(error_message(&packets[0]).as_deref(), Some("later"));
    }

    #[test]
    fn errors_keep_their_category_severity_and_subject_through_the_relay_and_the_bound() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let categories = [
            ErrorCategory::Playback,
            ErrorCategory::Library,
            ErrorCategory::Analysis,
            ErrorCategory::Tags,
            ErrorCategory::LastFm,
            ErrorCategory::Settings,
        ];
        let error_at = |index: usize| {
            let error = BridgeError::error(
                categories[index % categories.len()],
                format!("error {index}"),
            )
            .about(format!("/music/{index}.flac"));
            if index.is_multiple_of(2) {
                error
            } else {
                BridgeError {
                    severity: super::super::ErrorSeverity::Warning,
                    ..error
                }
            }
        };
        let total = MAX_PENDING_ERRORS + 3;
        for index in 0..total {
            runtime.process_bridge_events([BridgeEvent::Error(error_at(index))]);
        }

        let errors: Vec<BridgeError> = pending_packets(&mut runtime)
            .iter()
            .filter_map(|packet| section(packet, SECTION_ERROR))
            .map(|payload| decode_error_section(&payload))
            .collect();
        assert_eq!(errors.len(), MAX_PENDING_ERRORS + 1);
        // The count of earlier errors stands for errors of any category.
        assert_eq!(
            errors[0],
            BridgeError::warning(ErrorCategory::System, "3 earlier errors were not shown.")
        );
        let expected: Vec<BridgeError> = (3..total).map(error_at).collect();
        assert_eq!(errors[1..], expected[..]);
    }

    #[test]
    fn a_single_earlier_error_is_counted_in_the_singular() {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        for index in 0..=MAX_PENDING_ERRORS {
            runtime.process_bridge_events([BridgeEvent::Error(format!("error {index}").into())]);
        }
        let packets = pending_packets(&mut runtime);
        assert_eq!(packets.len(), MAX_PENDING_ERRORS + 1);
        assert_eq!(
            error_message(&packets[0]).as_deref(),
            Some("1 earlier error was not shown.")
        );
        assert_eq!(error_message(&packets[1]).as_deref(), Some("error 1"));
    }

    #[cfg(unix)]
    #[test]
    fn one_wakeup_per_drain() {
        let mut runtime = test_runtime_with_wake_pipe();
        for second in 0..20 {
            runtime.process_bridge_events([
                BridgeEvent::Snapshot(Box::new(snapshot_without_queue(second))),
                BridgeEvent::Error(format!("error {second}").into()),
            ]);
        }
        assert_eq!(drain_wakeup_fd(runtime.wake_read_fd), 1);

        // The UI drains, then acknowledges: nothing is left to wake it for.
        drain_runtime_queues(&mut runtime);
        runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));

        // A drain cut short by its budget is woken again for the rest.
        runtime.process_bridge_events([
            BridgeEvent::Error("first".to_string().into()),
            BridgeEvent::Error("second".to_string().into()),
        ]);
        assert!(runtime.pop_binary_event().is_some());
        runtime.ack_wakeup();
        assert!(wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));
        drain_runtime_queues(&mut runtime);
        runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));
        runtime.close_wakeup_pipe();
    }

    fn ffi_send_binary(handle: *mut FerrousFfiBridge, cmd: &[u8]) -> bool {
        // SAFETY: The tests pass a live bridge, and `cmd` is readable during the call.
        unsafe { ferrous_ffi_bridge_send_binary(handle, cmd.as_ptr(), cmd.len()) }
    }

    fn ffi_next_event(handle: *mut FerrousFfiBridge, timeout: Duration) -> Option<Vec<u8>> {
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            // SAFETY: The tests pass a live bridge; `len` is writable, and a
            // returned buffer of `len` bytes is copied, then freed once.
            unsafe {
                let mut len = 0usize;
                let ptr = ferrous_ffi_bridge_pop_binary_event(handle, &mut len as *mut usize);
                if !ptr.is_null() && len > 0 {
                    let bytes = std::slice::from_raw_parts(ptr, len).to_vec();
                    ferrous_ffi_bridge_free_binary_event(ptr, len);
                    return Some(bytes);
                }
            }
            thread::sleep(Duration::from_millis(10));
        }
        None
    }

    fn ffi_next_tree(handle: *mut FerrousFfiBridge, timeout: Duration) -> Option<(u32, Vec<u8>)> {
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            // SAFETY: The tests pass a live bridge; `len` and `version` are
            // writable, and a returned buffer of `len` bytes is copied, then
            // freed once.
            unsafe {
                let mut len = 0usize;
                let mut version = 0u32;
                let ptr = ferrous_ffi_bridge_pop_library_tree(
                    handle,
                    &mut len as *mut usize,
                    &mut version as *mut u32,
                );
                if !ptr.is_null() && len > 0 {
                    let bytes = std::slice::from_raw_parts(ptr, len).to_vec();
                    ferrous_ffi_bridge_free_library_tree(ptr, len);
                    return Some((version, bytes));
                }
            }
            thread::sleep(Duration::from_millis(10));
        }
        None
    }

    fn ffi_wait_for_mask(
        handle: *mut FerrousFfiBridge,
        section_mask_bit: u16,
        timeout: Duration,
    ) -> Option<Vec<u8>> {
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            let remaining = deadline.saturating_duration_since(Instant::now());
            let Some(packet) = ffi_next_event(handle, remaining.min(Duration::from_millis(100)))
            else {
                continue;
            };
            if packet.len() >= 12 {
                let (_, _, mask) = parse_packet_header(&packet);
                if (mask & section_mask_bit) != 0 {
                    return Some(packet);
                }
            }
        }
        None
    }

    #[cfg(unix)]
    fn test_runtime_with_wake_pipe() -> FfiRuntime {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        let (wake_read_fd, wake_write_fd) = create_nonblocking_pipe().expect("wake pipe");
        FfiRuntime::new(command_tx, wake_read_fd, wake_write_fd)
    }

    #[cfg(unix)]
    fn wake_fd_is_readable(fd: i32, timeout: Duration) -> bool {
        let timeout_ms = timeout.as_millis().min(i32::MAX as u128) as i32;
        let mut poll_fd = libc::pollfd {
            fd,
            events: libc::POLLIN,
            revents: 0,
        };
        loop {
            // SAFETY: `poll_fd` is one valid, writable `pollfd`.
            let rc = unsafe { libc::poll(&mut poll_fd, 1, timeout_ms) };
            if rc > 0 {
                return (poll_fd.revents & libc::POLLIN) != 0;
            }
            if rc == 0 {
                return false;
            }
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or_default();
            if err == libc::EINTR {
                continue;
            }
            return false;
        }
    }

    #[cfg(unix)]
    fn drain_wakeup_fd(fd: i32) -> usize {
        let mut total = 0usize;
        let mut buffer = [0u8; 64];
        loop {
            // SAFETY: `buffer` is writable for its length.
            let read = unsafe { libc::read(fd, buffer.as_mut_ptr().cast(), buffer.len()) };
            if read > 0 {
                total += read as usize;
                continue;
            }
            if read == 0 {
                return total;
            }
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or_default();
            if err == libc::EINTR {
                continue;
            }
            if err == libc::EAGAIN || err == libc::EWOULDBLOCK {
                return total;
            }
            return total;
        }
    }

    #[cfg(unix)]
    fn drain_runtime_queues(runtime: &mut FfiRuntime) {
        while runtime.pop_analysis_frame().is_some() {}
        while runtime.pop_precomputed_spectrogram().is_some() {}
        while runtime.pop_library_tree_frame().is_some() {}
        while runtime.pop_search_results_frame().is_some() {}
        while runtime.pop_binary_event().is_some() {}
    }

    #[cfg(unix)]
    #[test]
    fn wake_pipe_becomes_readable_when_work_is_queued() {
        let mut runtime = test_runtime_with_wake_pipe();

        runtime.process_bridge_events(vec![BridgeEvent::Snapshot(Box::new(sample_snapshot()))]);
        assert!(wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(50)
        ));
        drain_runtime_queues(&mut runtime);
        runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));

        runtime.push_search_results_frame(7, vec![1, 2, 3]);
        assert!(wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(50)
        ));
        drain_runtime_queues(&mut runtime);
        runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));

        runtime.process_bridge_events(vec![BridgeEvent::Error("bad command".to_string().into())]);
        assert!(wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(50)
        ));
        drain_runtime_queues(&mut runtime);
        runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(0)
        ));

        let mut stopped_runtime = test_runtime_with_wake_pipe();
        stopped_runtime.process_bridge_events(vec![BridgeEvent::Stopped]);
        assert!(wake_fd_is_readable(
            stopped_runtime.wake_read_fd,
            Duration::from_millis(50)
        ));
        drain_runtime_queues(&mut stopped_runtime);
        stopped_runtime.ack_wakeup();
        assert!(!wake_fd_is_readable(
            stopped_runtime.wake_read_fd,
            Duration::from_millis(0)
        ));

        runtime.close_wakeup_pipe();
        stopped_runtime.close_wakeup_pipe();
    }

    #[cfg(unix)]
    #[test]
    fn wake_pipe_coalesces_repeated_queue_signals() {
        let mut runtime = test_runtime_with_wake_pipe();

        runtime.push_binary_event(vec![1]);
        runtime.push_binary_event(vec![2]);
        runtime.push_search_results_frame(9, vec![3, 4, 5]);

        assert!(wake_fd_is_readable(
            runtime.wake_read_fd,
            Duration::from_millis(50)
        ));
        assert_eq!(drain_wakeup_fd(runtime.wake_read_fd), 1);

        runtime.close_wakeup_pipe();
    }

    #[test]
    fn ffi_bridge_emits_snapshot_event_end_to_end() {
        let handle = ffi_bridge_create();
        assert!(!handle.is_null());

        let tree_evt = ffi_next_tree(handle, Duration::from_secs(4)).expect("tree frame");
        assert!(tree_evt.0 > 0);
        assert!(!tree_evt.1.is_empty());

        let snapshot_evt = ffi_wait_for_mask(handle, SECTION_PLAYBACK, Duration::from_secs(4))
            .expect("snapshot event");
        let (_, _, mask) = parse_packet_header(&snapshot_evt);
        assert_ne!(mask & SECTION_QUEUE, 0);
        assert_ne!(mask & SECTION_SETTINGS, 0);
        assert_eq!(mask & _SECTION_LIBRARY_TREE_RESERVED, 0);

        assert!(ffi_send_binary(handle, &encode_command(34, &[])));
        let stopped = ffi_wait_for_mask(handle, SECTION_STOPPED, Duration::from_secs(3));
        assert!(stopped.is_some());
        // SAFETY: `handle` came from `ferrous_ffi_bridge_create` and is not used again.
        unsafe { ferrous_ffi_bridge_destroy(handle) };
    }

    /// The deactivations the bridge's analysis has published, through the
    /// function the UI reads them with.
    fn ffi_spectrogram_stops(handle: *mut FerrousFfiBridge) -> (u64, u64) {
        let (mut count, mut generation) = (u64::MAX, u64::MAX);
        // SAFETY: `handle` is live and both pointers are to locals.
        assert!(unsafe {
            ferrous_ffi_bridge_spectrogram_stops(handle, &mut count, &mut generation)
        });
        (count, generation)
    }

    #[test]
    fn ffi_bridge_publishes_spectrogram_deactivations_end_to_end() {
        let mut count = 7;
        let mut generation = 7;
        // SAFETY: A null handle or pointer is rejected without a write.
        unsafe {
            assert!(!ferrous_ffi_bridge_spectrogram_stops(
                std::ptr::null_mut(),
                &mut count,
                &mut generation
            ));
        }
        assert_eq!((count, generation), (7, 7));
        let handle = ffi_bridge_create();
        assert!(!handle.is_null());
        // SAFETY: `handle` is live; the null pointer is rejected.
        unsafe {
            assert!(!ferrous_ffi_bridge_spectrogram_stops(
                handle,
                std::ptr::null_mut(),
                &mut generation
            ));
        }
        assert_eq!(ffi_spectrogram_stops(handle), (0, 0));
        let wait_for = |count: u64| {
            let deadline = Instant::now() + Duration::from_secs(4);
            loop {
                let stops = ffi_spectrogram_stops(handle);
                if stops.0 == count {
                    return stops;
                }
                assert!(
                    Instant::now() < deadline,
                    "no deactivation {count}: {stops:?}"
                );
                std::thread::sleep(Duration::from_millis(2));
            }
        };
        // SetSpectrogramActive, off, on and off again.
        assert!(ffi_send_binary(handle, &encode_command(0x40, &[0])));
        let (_, first) = wait_for(1);
        assert!(first > 0);
        assert!(ffi_send_binary(handle, &encode_command(0x40, &[1])));
        assert!(ffi_send_binary(handle, &encode_command(0x40, &[0])));
        let (_, second) = wait_for(2);
        // Each turn makes a generation of its own.
        assert!(second > first);
        // SAFETY: `handle` came from `ferrous_ffi_bridge_create` and is not used again.
        unsafe { ferrous_ffi_bridge_destroy(handle) };
    }

    #[test]
    fn ffi_bridge_reports_error_for_bad_command_end_to_end() {
        let handle = ffi_bridge_create();
        assert!(!handle.is_null());

        // Each rejected seek is answered with an error, not a panic.
        for seconds in [-1.0, f64::NAN, f64::INFINITY, 1e30, f64::MAX] {
            assert!(!ffi_send_binary(
                handle,
                &encode_command(7, &seconds.to_le_bytes())
            ));
            let error_evt = ffi_wait_for_mask(handle, SECTION_ERROR, Duration::from_secs(3))
                .unwrap_or_else(|| panic!("no error event for a seek to {seconds}"));
            let (_, _, mask) = parse_packet_header(&error_evt);
            assert_ne!(mask & SECTION_ERROR, 0);
        }

        // The bridge still shuts down cleanly after the rejected commands.
        assert!(ffi_send_binary(handle, &encode_command(34, &[])));
        let stopped = ffi_wait_for_mask(handle, SECTION_STOPPED, Duration::from_secs(3))
            .expect("no stopped event after the shutdown command");
        // A failed bridge stops with an error section as well.
        let (_, _, mask) = parse_packet_header(&stopped);
        assert_eq!(mask, SECTION_STOPPED);
        // SAFETY: `handle` came from `ferrous_ffi_bridge_create` and is not used again.
        unsafe { ferrous_ffi_bridge_destroy(handle) };
    }

    #[test]
    fn queue_undo_section_layout_matches_the_qt_decoder() {
        // Mirrored by BridgeClientTest::queueUndoSectionIsDecoded.
        let state = QueueUndoState {
            offer_id: 7,
            kind: Some(super::super::QueueUndoKind::Removed),
            redo_id: 6,
            redo_kind: Some(super::super::QueueUndoKind::Moved),
            restored: Some(super::super::QueueUndoRestored {
                id: 5,
                revision: 9,
                ranges: vec![(1, 2), (6, 1)],
            }),
        };
        let mut expected = Vec::new();
        expected.extend_from_slice(&7_u64.to_le_bytes());
        expected.push(2);
        expected.extend_from_slice(&6_u64.to_le_bytes());
        expected.push(4);
        expected.extend_from_slice(&5_u64.to_le_bytes());
        expected.extend_from_slice(&9_u64.to_le_bytes());
        expected.extend_from_slice(&2_u32.to_le_bytes());
        for value in [1_u32, 2, 6, 1] {
            expected.extend_from_slice(&value.to_le_bytes());
        }
        assert_eq!(encode_queue_undo_section(&state), expected);
        assert_eq!(
            encode_queue_undo_section(&QueueUndoState::default()),
            [0_u8; 38].to_vec()
        );
        assert!(matches!(
            parse_binary_command(&encode_command(68, &7_u64.to_le_bytes())),
            Ok(Some(BridgeCommand::Queue(BridgeQueueCommand::Undo(7))))
        ));
        assert!(parse_binary_command(&encode_command(68, &[1, 2, 3])).is_err());
        assert!(matches!(
            parse_binary_command(&encode_command(79, &6_u64.to_le_bytes())),
            Ok(Some(BridgeCommand::Queue(BridgeQueueCommand::Redo(6))))
        ));
        assert!(parse_binary_command(&encode_command(79, &[1, 2, 3])).is_err());
    }

    #[test]
    fn queue_undo_kinds_keep_their_values_on_the_wire() {
        // BridgeClientTest::queueUndoSectionIsDecoded decodes these values.
        use super::super::QueueUndoKind::{Added, Cleared, Moved, PlayedNext, Removed, Replaced};
        for (kind, value) in [
            (Cleared, 1),
            (Removed, 2),
            (Replaced, 3),
            (Moved, 4),
            (Added, 5),
            (PlayedNext, 6),
        ] {
            let state = QueueUndoState {
                offer_id: 7,
                kind: Some(kind),
                redo_id: 8,
                redo_kind: Some(kind),
                ..QueueUndoState::default()
            };
            let section = encode_queue_undo_section(&state);
            assert_eq!((section[8], section[17]), (value, value), "{kind:?}");
        }
    }

    /// The UI's view of the queue undo section.
    #[derive(Debug, Default, PartialEq, Eq)]
    struct TestQueueUndo {
        offer_id: u64,
        kind: u8,
        redo_id: u64,
        redo_kind: u8,
        restored_id: u64,
        restored_revision: u64,
        ranges: Vec<(u32, u32)>,
    }

    fn decode_queue_undo_section(section: &[u8]) -> TestQueueUndo {
        let mut offset = 0;
        let mut decoded = TestQueueUndo {
            offer_id: read_u64(section, &mut offset),
            ..TestQueueUndo::default()
        };
        decoded.kind = section[offset];
        offset += 1;
        decoded.redo_id = read_u64(section, &mut offset);
        decoded.redo_kind = section[offset];
        offset += 1;
        decoded.restored_id = read_u64(section, &mut offset);
        decoded.restored_revision = read_u64(section, &mut offset);
        for _ in 0..read_u32(section, &mut offset) {
            decoded.ranges.push((
                read_u32(section, &mut offset),
                read_u32(section, &mut offset),
            ));
        }
        assert_eq!(offset, section.len(), "the whole section is read");
        decoded
    }

    /// What the UI learns from the bridge's packets about the queue.
    #[derive(Default)]
    struct TestUiUndo {
        queue: TestUiQueue,
        undo: TestQueueUndo,
        errors: Vec<String>,
    }

    impl TestUiUndo {
        fn wait(
            &mut self,
            handle: *mut FerrousFfiBridge,
            what: &str,
            done: impl Fn(&Self) -> bool,
        ) {
            let deadline = Instant::now() + Duration::from_secs(10);
            while !done(self) {
                assert!(
                    Instant::now() < deadline,
                    "{what}: {:?} {:?}",
                    self.queue.paths,
                    self.undo
                );
                let Some(packet) = ffi_next_event(handle, Duration::from_millis(100)) else {
                    continue;
                };
                if let Some(queue) = section(&packet, SECTION_QUEUE) {
                    self.queue.apply(&queue);
                }
                if let Some(undo) = section(&packet, SECTION_QUEUE_UNDO) {
                    self.undo = decode_queue_undo_section(&undo);
                }
                if let Some(error) = section(&packet, SECTION_ERROR) {
                    // The category, the severity, the subject, the message.
                    let mut offset = 2;
                    let _subject = read_string(&error, &mut offset);
                    let message = read_string(&error, &mut offset);
                    self.errors
                        .push(format!("{} {} {message}", error[0], error[1]));
                }
            }
        }
    }

    #[test]
    fn a_cleared_queue_comes_back_and_goes_again_through_the_protocol_and_stale_offers_are_refused()
    {
        let dir = std::env::temp_dir().join(format!("ferrous-ffi-undo-{}", std::process::id()));
        std::fs::create_dir_all(&dir).expect("fixture dir");
        let tracks: Vec<String> = ["a", "b", "c"]
            .iter()
            .map(|name| {
                let path = dir.join(format!("{name}.flac"));
                std::fs::write(&path, b"stub").expect("fixture track");
                std::fs::canonicalize(path)
                    .expect("canonical track")
                    .to_string_lossy()
                    .into_owned()
            })
            .collect();
        let handle = ffi_bridge_with(BridgeRuntimeOptions::default());
        let mut ui = TestUiUndo::default();
        let mut append = Vec::new();
        append.extend_from_slice(&3_u32.to_le_bytes());
        for track in &tracks {
            append.extend_from_slice(&u32::try_from(track.len()).unwrap().to_le_bytes());
            append.extend_from_slice(track.as_bytes());
        }
        assert!(ffi_send_binary(handle, &encode_command(16, &append)));
        ui.wait(handle, "the appended queue", |ui| ui.queue.paths == tracks);

        assert!(ffi_send_binary(handle, &encode_command(12, &[])));
        ui.wait(handle, "the undo of the clear", |ui| {
            ui.queue.paths.is_empty() && ui.undo.offer_id != 0
        });
        assert_eq!(ui.undo.kind, 1);
        let id = ui.undo.offer_id;
        assert!(ffi_send_binary(
            handle,
            &encode_command(68, &id.to_le_bytes())
        ));
        ui.wait(handle, "the restored queue", |ui| {
            ui.queue.paths == tracks && ui.undo.restored_id == id
        });
        // The append that filled the queue is next to undo.
        assert_ne!(ui.undo.offer_id, id);
        assert_eq!(ui.undo.kind, 5);
        // Later refreshes of the rows' details move the revision on, and
        // leave the restored rows where they are.
        assert!(ui.undo.restored_revision > 0);
        assert!(ui.undo.restored_revision <= ui.queue.revision);

        // The same undo again is stale: the queue changed since the clear.
        assert!(ffi_send_binary(
            handle,
            &encode_command(68, &id.to_le_bytes())
        ));
        ui.wait(handle, "the refusal", |ui| !ui.errors.is_empty());
        // A Playback (1) warning (0).
        assert_eq!(
            ui.errors,
            [format!(
                "1 0 {}",
                super::super::queue_undo::STALE_UNDO_MESSAGE
            )]
        );
        assert_eq!(ui.queue.paths, tracks);

        // The undo left the clear to redo.
        assert_eq!(ui.undo.redo_kind, 1);
        let redo = ui.undo.redo_id;
        assert!(redo != 0 && redo != id);
        assert!(ffi_send_binary(
            handle,
            &encode_command(79, &redo.to_le_bytes())
        ));
        ui.wait(handle, "the redone clear", |ui| {
            ui.queue.paths.is_empty() && ui.undo.offer_id != 0
        });
        assert_eq!((ui.undo.kind, ui.undo.redo_id), (1, 0));

        // The same redo again is stale: the redo changed the queue.
        assert!(ffi_send_binary(
            handle,
            &encode_command(79, &redo.to_le_bytes())
        ));
        ui.wait(handle, "the refusal of the redo", |ui| ui.errors.len() == 2);
        assert_eq!(
            ui.errors[1],
            format!("1 0 {}", super::super::queue_undo::STALE_REDO_MESSAGE)
        );
        assert!(ui.queue.paths.is_empty());

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        unsafe { ferrous_ffi_bridge_destroy(handle) };
        let _ = std::fs::remove_dir_all(dir);
    }

    /// Start a bridge as the UI does, failing the test if it cannot start.
    fn ffi_bridge_create() -> *mut FerrousFfiBridge {
        let mut reason = [0_u8; 256];
        let mut len = usize::MAX;
        // SAFETY: `reason` is writable for its length and `len` for a `usize`.
        let handle =
            unsafe { ferrous_ffi_bridge_create(reason.as_mut_ptr(), reason.len(), &raw mut len) };
        assert!(
            !handle.is_null(),
            "the bridge did not start: {}",
            String::from_utf8_lossy(&reason[..len.min(reason.len())])
        );
        assert_eq!(len, 0);
        handle
    }

    #[test]
    fn a_bridge_that_cannot_start_says_why() {
        test_hooks::panic_at("ferrous_ffi_bridge_create");
        let mut reason = [0xff_u8; 256];
        let mut len = usize::MAX;
        // SAFETY: `reason` is writable for its length and `len` for a `usize`.
        let handle =
            unsafe { ferrous_ffi_bridge_create(reason.as_mut_ptr(), reason.len(), &raw mut len) };
        assert!(handle.is_null());
        assert_eq!(
            std::str::from_utf8(&reason[..len]),
            Ok("internal error in ferrous_ffi_bridge_create: \
                test panic at ferrous_ffi_bridge_create")
        );

        // Without a buffer, it still fails without writing one.
        test_hooks::panic_at("ferrous_ffi_bridge_create");
        let mut len = usize::MAX;
        // SAFETY: A null buffer is allowed; `len` is writable.
        let handle = unsafe { ferrous_ffi_bridge_create(std::ptr::null_mut(), 64, &raw mut len) };
        assert!(handle.is_null());
        assert_eq!(len, 0);
    }

    #[test]
    fn a_start_failure_reason_is_cut_to_the_buffer_at_a_character_boundary() {
        let reason = "could not start: \u{e9}t\u{e9}";
        for (capacity, expected) in [
            (0, ""),
            (17, "could not start: "),
            (18, "could not start: "),
            (19, "could not start: \u{e9}"),
            (64, reason),
        ] {
            let mut buf = [0_u8; 64];
            let mut len = usize::MAX;
            // SAFETY: `buf` is writable for 64 bytes, at least `capacity`,
            // and `len` for a `usize`.
            unsafe { write_reason(reason, buf.as_mut_ptr(), capacity, &raw mut len) };
            assert_eq!(std::str::from_utf8(&buf[..len]), Ok(expected), "{capacity}");
        }
        // Nothing is written through null pointers.
        // SAFETY: Null pointers are allowed.
        unsafe { write_reason(reason, std::ptr::null_mut(), 64, std::ptr::null_mut()) };
    }

    /// Start a bridge with `options` behind the same handle the UI gets.
    fn ffi_bridge_with(options: BridgeRuntimeOptions) -> *mut FerrousFfiBridge {
        let handle = FrontendBridgeHandle::spawn_with_options(options).expect("spawn bridge");
        Box::into_raw(Box::new(connect_bridge(handle).expect("connect bridge")))
    }

    /// A bridge that saves its state, as the app's does, starting from no
    /// saved state. It saves in the test's config directory, which the test
    /// makes its own with [`crate::paths::TestConfigDir`] so that no other
    /// test's save reaches it.
    fn ffi_bridge_saving_state() -> *mut FerrousFfiBridge {
        for path in [config::settings_path(), config::session_path()]
            .into_iter()
            .flatten()
        {
            let _ = std::fs::remove_file(path);
        }
        ffi_bridge_with(BridgeRuntimeOptions {
            persisted_state_enabled: true,
            ..BridgeRuntimeOptions::default()
        })
    }

    fn ffi_set_db_range(handle: *mut FerrousFfiBridge, value: f32) {
        assert!(ffi_send_binary(
            handle,
            &encode_command(27, &value.to_le_bytes())
        ));
    }

    fn saved_settings() -> String {
        std::fs::read_to_string(config::settings_path().expect("settings path"))
            .expect("read the saved settings")
    }

    /// Files in the config directory that a save left behind.
    fn leftover_temporary_files() -> Vec<String> {
        let dir = config::config_base_path().expect("config dir");
        std::fs::read_dir(dir)
            .expect("read the config dir")
            .map(|entry| {
                entry
                    .expect("dir entry")
                    .file_name()
                    .to_string_lossy()
                    .into_owned()
            })
            .filter(|name| std::path::Path::new(name).extension() == Some("tmp".as_ref()))
            .collect()
    }

    #[test]
    fn destroy_returns_after_saving_settings_changed_just_before() {
        let _config = crate::paths::TestConfigDir::new();
        let handle = ffi_bridge_saving_state();
        ffi_set_db_range(handle, 123.0);

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });

        assert!(
            saved_settings().contains("db_range=123.00"),
            "{}",
            saved_settings()
        );
        assert!(config::session_path().expect("session path").exists());
    }

    #[test]
    fn bridges_saving_settings_back_to_back_keep_the_last_ones() {
        let _config = crate::paths::TestConfigDir::new();
        for value in [111.0_f32, 122.0, 133.0] {
            let handle = ffi_bridge_saving_state();
            ffi_set_db_range(handle, value);
            // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
            assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
        }

        assert!(
            saved_settings().contains("db_range=133.00"),
            "{}",
            saved_settings()
        );
        assert_eq!(leftover_temporary_files(), Vec::<String>::new());
    }

    /// A Last.fm service that waits for `release` before it confirms
    /// shutdown, as if it were saving its queue, and then sets `saved`.
    fn slow_lastfm(
        release: crossbeam_channel::Receiver<()>,
        saved: Arc<AtomicBool>,
    ) -> (
        crate::lastfm::Handle,
        crossbeam_channel::Receiver<crate::lastfm::Event>,
    ) {
        let (handle, commands) = crate::lastfm::test_support::command_handle();
        thread::spawn(move || {
            while let Ok(command) = commands.recv() {
                if let crate::lastfm::Command::Shutdown(done) = command {
                    let _ = release.recv();
                    saved.store(true, Ordering::SeqCst);
                    let _ = done.send(Ok(()));
                    return;
                }
            }
        });
        let (_event_tx, events) = crossbeam_channel::unbounded();
        (handle, events)
    }

    #[test]
    fn destroy_returns_after_lastfm_has_saved_its_queue() {
        let (release_tx, release_rx) = crossbeam_channel::bounded(1);
        let saved = Arc::new(AtomicBool::new(false));
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            lastfm: Some(slow_lastfm(release_rx, Arc::clone(&saved))),
            ..BridgeRuntimeOptions::default()
        });
        // The save finishes while destroy waits.
        release_tx.send(()).expect("release the save");

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });

        assert!(saved.load(Ordering::SeqCst));
    }

    #[test]
    fn destroy_gives_up_on_a_bridge_that_does_not_stop_in_time() {
        let (release_tx, release_rx) = crossbeam_channel::bounded(1);
        let saved = Arc::new(AtomicBool::new(false));
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            lastfm: Some(slow_lastfm(release_rx, Arc::clone(&saved))),
            ..BridgeRuntimeOptions::default()
        });
        // SAFETY: `handle` is live until it is destroyed below.
        unsafe { (*handle).shutdown_timeout = Duration::from_millis(50) };

        // The Last.fm save is held until destroy has returned.
        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(!unsafe { ferrous_ffi_bridge_destroy(handle) });

        assert!(!saved.load(Ordering::SeqCst));
        release_tx.send(()).expect("release the save");
    }

    #[test]
    fn destroy_saves_a_scrobble_queued_behind_a_lastfm_request_that_does_not_answer() {
        let dir = crate::paths::test_root().join("ffi-lastfm-blocked-request");
        let _ = std::fs::remove_dir_all(&dir);
        let queue_path = dir.join("lastfm_queue.json");
        let (transport, blocked) = crate::lastfm::test_support::BlockingTransport::new();
        let (lastfm, events) =
            crate::lastfm::test_support::spawn_connected(transport, queue_path.clone());
        lastfm.command(crate::lastfm::Command::QueueScrobble(scrobble(0)));
        blocked
            .started
            .recv_timeout(Duration::from_secs(5))
            .expect("the scrobble is sent");
        // Accepted while Last.fm waits for the request, so only in memory.
        lastfm.command(crate::lastfm::Command::QueueScrobble(scrobble(1)));
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            lastfm: Some((lastfm, events)),
            ..BridgeRuntimeOptions::default()
        });

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });

        let saved: Vec<crate::lastfm::ScrobbleEntry> =
            serde_json::from_slice(&std::fs::read(&queue_path).expect("read the queue"))
                .expect("parse the queue");
        assert_eq!(saved, vec![scrobble(0), scrobble(1)]);
        assert_eq!(blocked.answered(), 0, "the request is still running");
        blocked.release.send(()).expect("release the request");
    }

    #[test]
    fn destroy_reports_scrobbles_lastfm_could_only_keep_in_memory() {
        let dir = crate::paths::test_root().join("ffi-lastfm-unreadable-queue");
        let _ = std::fs::remove_dir_all(&dir);
        // A directory in place of the queue file cannot be read or replaced.
        let queue_path = dir.join("lastfm_queue.json");
        std::fs::create_dir_all(&queue_path).expect("create directory at queue path");
        let (lastfm, events) = crate::lastfm::test_support::spawn_connected(
            crate::lastfm::test_support::OfflineTransport,
            queue_path.clone(),
        );
        lastfm.command(crate::lastfm::Command::QueueScrobble(scrobble(0)));
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            lastfm: Some((lastfm, events)),
            ..BridgeRuntimeOptions::default()
        });

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(!unsafe { ferrous_ffi_bridge_destroy(handle) });

        assert!(queue_path.is_dir());
    }

    fn scrobble(index: i64) -> crate::lastfm::ScrobbleEntry {
        crate::lastfm::ScrobbleEntry {
            account: "tester".to_string(),
            artist: "Artist".to_string(),
            track: format!("Track {index}"),
            album: String::new(),
            track_number: None,
            duration_seconds: Some(200),
            timestamp_utc: 1_700_000_000 + index,
        }
    }

    #[test]
    fn destroy_reports_a_lastfm_queue_that_was_not_confirmed_saved() {
        let (lastfm, commands) = crate::lastfm::test_support::command_handle();
        // Stops without confirming that the queue was saved.
        thread::spawn(move || {
            while let Ok(command) = commands.recv() {
                if let crate::lastfm::Command::Shutdown(done) = command {
                    drop(done);
                    return;
                }
            }
        });
        let (_event_tx, events) = crossbeam_channel::unbounded();
        let handle = ffi_bridge_with(BridgeRuntimeOptions {
            lastfm: Some((lastfm, events)),
            ..BridgeRuntimeOptions::default()
        });

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(!unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    fn ffi_send_save_state(handle: *mut FerrousFfiBridge, request_id: u32) {
        assert!(ffi_send_binary(
            handle,
            &encode_command(66, &request_id.to_le_bytes())
        ));
    }

    /// A failed save's answer as the UI reads it: what it could not save as
    /// bits, each reason's cause value and folder, and the system's text.
    #[derive(Debug, PartialEq, Eq)]
    struct DecodedQuitSaveFailure {
        subjects: u8,
        reasons: Vec<(u8, String)>,
        detail: String,
    }

    /// The next answer to a save request: its request ID, and `None` for
    /// success or what the user is shown.
    fn ffi_next_state_saved(
        handle: *mut FerrousFfiBridge,
    ) -> (u32, Option<DecodedQuitSaveFailure>) {
        let packet = ffi_wait_for_mask(handle, SECTION_STATE_SAVED, Duration::from_secs(5))
            .expect("the bridge answers");
        let (_, _, mask) = parse_packet_header(&packet);
        assert_eq!(mask, SECTION_STATE_SAVED);
        let payload = section(&packet, SECTION_STATE_SAVED).expect("the answer");
        let (request_id, failure) = decode_state_saved_section(&payload);
        (request_id, failure)
    }

    /// A save's answer, as `BinaryBridgeCodec` reads it: the request ID,
    /// the success flag, the bits, the reasons, and the text.
    fn decode_state_saved_section(payload: &[u8]) -> (u32, Option<DecodedQuitSaveFailure>) {
        let mut offset = 0;
        let request_id = read_u32(payload, &mut offset);
        let saved = payload[offset] != 0;
        let subjects = payload[offset + 1];
        let count = usize::from(payload[offset + 2]);
        assert!(count <= QUIT_SAVE_REASONS_MAX, "{count} reasons");
        offset += 3;
        let reasons = (0..count)
            .map(|_| {
                let cause = payload[offset];
                offset += 1;
                (cause, read_string(payload, &mut offset))
            })
            .collect();
        let failure = DecodedQuitSaveFailure {
            subjects,
            reasons,
            detail: read_string(payload, &mut offset),
        };
        assert_eq!(offset, payload.len(), "nothing follows the text");
        if saved {
            assert_eq!(failure.subjects, 0);
            assert!(failure.reasons.is_empty());
            assert!(failure.detail.is_empty());
        } else {
            assert_ne!(failure.subjects, 0, "a failure says what it concerns");
        }
        (request_id, (!saved).then_some(failure))
    }

    /// Ask the bridge to save its state, and return its answer: `None` for
    /// success, or what the user is shown.
    fn ffi_save_state(handle: *mut FerrousFfiBridge) -> Option<DecodedQuitSaveFailure> {
        ffi_send_save_state(handle, 7);
        let (request_id, message) = ffi_next_state_saved(handle);
        assert_eq!(request_id, 7);
        message
    }

    #[test]
    fn save_state_answers_whether_settings_and_queue_reached_the_disk() {
        let _config = crate::paths::TestConfigDir::new();
        let handle = ffi_bridge_saving_state();
        ffi_set_db_range(handle, 101.0);
        assert_eq!(ffi_save_state(handle), None);
        assert!(saved_settings().contains("db_range=101.00"));
        assert!(config::session_path().expect("session path").exists());

        // Nothing can be renamed over a directory.
        let settings_path = config::settings_path().expect("settings path");
        std::fs::remove_file(&settings_path).expect("remove the settings");
        std::fs::create_dir(&settings_path).expect("block the settings");
        ffi_set_db_range(handle, 102.0);
        let failure = ffi_save_state(handle).expect("the save fails");
        // The settings alone, with no cause the UI can name: a directory is
        // in the way, in the settings' folder. The system's text names the
        // file.
        assert_eq!(failure.subjects, 1, "{failure:?}");
        let folder = settings_path.parent().expect("the config folder");
        assert_eq!(
            failure.reasons,
            vec![(SaveCause::Other as u8, folder.display().to_string())],
            "{failure:?}"
        );
        assert!(
            failure.detail.starts_with("failed to replace ")
                && failure
                    .detail
                    .contains(&settings_path.display().to_string()),
            "{failure:?}"
        );

        // Retrying once the cause is gone saves the latest settings.
        std::fs::remove_dir(&settings_path).expect("unblock the settings");
        assert_eq!(ffi_save_state(handle), None);
        assert!(saved_settings().contains("db_range=102.00"));

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    #[test]
    fn save_state_tells_a_folder_it_may_not_write_in_by_its_cause() {
        use std::os::unix::fs::PermissionsExt;

        let _config = crate::paths::TestConfigDir::new();
        let handle = ffi_bridge_saving_state();
        assert_eq!(ffi_save_state(handle), None);
        let folder = config::settings_path()
            .expect("settings path")
            .parent()
            .expect("the config folder")
            .to_path_buf();
        let before = std::fs::metadata(&folder).expect("folder").permissions();
        std::fs::set_permissions(&folder, std::fs::Permissions::from_mode(0o555))
            .expect("restrict the folder");
        // Root may write whatever the permissions say.
        let restricted = std::fs::write(folder.join("probe"), b"").is_err();
        let failure = restricted.then(|| {
            ffi_set_db_range(handle, 103.0);
            ffi_save_state(handle)
        });
        std::fs::set_permissions(&folder, before).expect("restore the folder");
        if let Some(failure) = failure {
            let failure = failure.expect("the save fails");
            // Both files, for the one cause in the one folder, which is
            // named, with a line of the system's text for each.
            assert_eq!(failure.subjects, 0b011, "{failure:?}");
            assert_eq!(
                failure.reasons,
                vec![(SaveCause::Permission as u8, folder.display().to_string())],
                "{failure:?}"
            );
            assert_eq!(failure.detail.lines().count(), 2, "{failure:?}");
            assert!(
                failure
                    .detail
                    .lines()
                    .all(|line| line.ends_with("Permission denied (os error 13)")),
                "{failure:?}"
            );
        } else {
            eprintln!("skipping: this user may write whatever the permissions say");
        }

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    #[test]
    fn a_save_before_quitting_is_answered_as_the_qt_decoder_reads_it() {
        use crate::save_cause::SaveProblem;

        // Mirrored by tst_bridge_client's aFailedSaveBeforeQuitDecodesWhatAndWhy.
        let failure = QuitSaveFailure::settings(
            SaveProblem::io(std::io::ErrorKind::PermissionDenied, "a: denied")
                .saving(std::path::Path::new("/c/a")),
        )
        .and(QuitSaveFailure::scrobbles(SaveProblem::io(
            std::io::ErrorKind::StorageFull,
            "b: full",
        )));
        let packet = encode_state_saved_event(5, &Err(failure));
        // The bits, then two reasons: Permission in /c, and NoSpace in no
        // folder named.
        let mut expected = vec![5, 0, 0, 0, 0, 0b101, 2, 1];
        expected.extend_from_slice(&2_u32.to_le_bytes());
        expected.extend_from_slice(b"/c");
        expected.push(3);
        expected.extend_from_slice(&0_u32.to_le_bytes());
        expected.extend_from_slice(&17_u32.to_le_bytes());
        expected.extend_from_slice(b"a: denied\nb: full");
        assert_eq!(section(&packet, SECTION_STATE_SAVED), Some(expected));

        let packet = encode_state_saved_event(9, &Ok(()));
        assert_eq!(
            section(&packet, SECTION_STATE_SAVED),
            Some(vec![9, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0])
        );

        // No more reasons than the UI takes.
        let many = QuitSaveFailure {
            settings: true,
            reasons: (0..5)
                .map(|i| QuitSaveReason {
                    cause: SaveCause::Permission,
                    folder: Some(PathBuf::from(format!("/f{i}"))),
                })
                .collect(),
            ..QuitSaveFailure::default()
        };
        let (_, decoded) = decode_state_saved_section(
            &section(
                &encode_state_saved_event(1, &Err(many)),
                SECTION_STATE_SAVED,
            )
            .unwrap(),
        );
        assert_eq!(
            decoded.expect("a failure").reasons.len(),
            QUIT_SAVE_REASONS_MAX
        );

        // Each cause has the value `QuitSaveCause` in BinaryBridgeCodec.h gives it.
        for (cause, value) in [
            (SaveCause::Other, 0),
            (SaveCause::Permission, 1),
            (SaveCause::ReadOnlyFileSystem, 2),
            (SaveCause::NoSpace, 3),
            (SaveCause::Busy, 4),
            (SaveCause::NotLoaded, 5),
        ] {
            assert_eq!(cause as u8, value, "{cause:?}");
        }
    }

    #[test]
    fn save_state_answers_each_request_with_its_own_id() {
        let _config = crate::paths::TestConfigDir::new();
        let handle = ffi_bridge_saving_state();
        // A retry sent before the first answer arrived.
        ffi_send_save_state(handle, 1);
        ffi_send_save_state(handle, u32::MAX);
        assert_eq!(ffi_next_state_saved(handle), (1, None));
        assert_eq!(ffi_next_state_saved(handle), (u32::MAX, None));
        // A save request must say which attempt it is.
        assert!(parse_binary_command(&encode_command(66, &[])).is_err());

        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    #[test]
    fn save_state_succeeds_when_state_is_not_persisted() {
        let handle = ffi_bridge_with(BridgeRuntimeOptions::default());
        assert_eq!(ffi_save_state(handle), None);
        // SAFETY: `handle` came from `ffi_bridge_with` and is not used again.
        assert!(unsafe { ferrous_ffi_bridge_destroy(handle) });
    }

    /// The reason in a packet that reports a stop the UI did not ask for.
    fn failure_message(packet: &[u8]) -> Option<String> {
        let (_, _, mask) = parse_packet_header(packet);
        if mask != SECTION_ERROR | SECTION_STOPPED {
            return None;
        }
        let mut offset = 12;
        let section_len = read_u32(packet, &mut offset) as usize;
        let error = decode_error_section(&packet[offset..offset + section_len]);
        assert_eq!(error.category, ErrorCategory::System);
        assert_eq!(error.severity, super::super::ErrorSeverity::Error);
        Some(error.message)
    }

    /// The error in an error section, as the UI reads it.
    fn decode_error_section(payload: &[u8]) -> BridgeError {
        let category = match payload[0] {
            0 => ErrorCategory::System,
            1 => ErrorCategory::Playback,
            2 => ErrorCategory::Library,
            3 => ErrorCategory::Analysis,
            4 => ErrorCategory::Tags,
            5 => ErrorCategory::LastFm,
            6 => ErrorCategory::Settings,
            other => panic!("unknown error category {other}"),
        };
        let severity = match payload[1] {
            0 => super::super::ErrorSeverity::Warning,
            1 => super::super::ErrorSeverity::Error,
            other => panic!("unknown error severity {other}"),
        };
        let mut offset = 2;
        let subject = read_string(payload, &mut offset);
        let message = read_string(payload, &mut offset);
        let detail = read_string(payload, &mut offset);
        let failed_to_play = match payload[offset] {
            0 => false,
            1 => true,
            other => panic!("unknown failed-to-play flag {other}"),
        };
        assert_eq!(offset + 1, payload.len(), "nothing follows the flag");
        BridgeError {
            category,
            severity,
            subject,
            message,
            text: None,
            detail,
            failed_to_play,
        }
    }

    fn relay_shared() -> Arc<FfiShared> {
        let (command_tx, _command_rx) = crossbeam_channel::unbounded();
        Arc::new(FfiShared::new(
            FfiRuntime::new(command_tx, -1, -1),
            Arc::new(AtomicU64::new(0)),
            Arc::default(),
        ))
    }

    #[test]
    fn a_command_the_ended_bridge_cannot_take_fails_and_tells_the_ui_once() {
        let (command_tx, command_rx) = crossbeam_channel::unbounded();
        drop(command_rx);
        let mut runtime = FfiRuntime::new(command_tx, -1, -1);
        let snapshot = encode_command(33, &[]);

        assert!(!runtime.send_command(parse_binary_command(&snapshot)));
        let packet = runtime.pop_binary_event().expect("failure event");
        assert_eq!(
            failure_message(&packet).as_deref(),
            Some(BACKEND_STOPPED_MESSAGE)
        );
        assert!(!runtime.send_command(parse_binary_command(&snapshot)));
        assert!(runtime.pop_binary_event().is_none());
    }

    // The status bar calls the bridge the playback engine, so the reasons
    // its tooltip shows do as well.
    #[test]
    fn a_stopped_engine_is_named_an_engine() {
        for message in [
            BACKEND_STOPPED_MESSAGE.to_string(),
            super::super::engine_stopped_after("internal error in the bridge thread"),
        ] {
            assert!(
                message.starts_with("The playback engine stopped"),
                "{message}"
            );
            assert!(!message.contains("backend"), "{message}");
        }
    }

    #[test]
    fn the_relay_reports_a_bridge_that_ends_without_stopping() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        event_tx
            .send(BridgeEvent::Error("sent before".into()))
            .unwrap();
        drop(event_tx);

        run_ffi_relay_loop(Arc::clone(&shared), event_rx);

        let mut runtime = shared.lock_runtime();
        let first = runtime.pop_binary_event().expect("the earlier error");
        assert_eq!(parse_packet_header(&first).2, SECTION_ERROR);
        let failure = runtime.pop_binary_event().expect("the failure");
        assert_eq!(
            failure_message(&failure).as_deref(),
            Some(BACKEND_STOPPED_MESSAGE)
        );
        assert!(runtime.pop_binary_event().is_none());
    }

    #[test]
    fn the_relay_does_not_report_a_bridge_that_stopped_normally() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        event_tx.send(BridgeEvent::Stopped).unwrap();
        drop(event_tx);

        run_ffi_relay_loop(Arc::clone(&shared), event_rx);

        let mut runtime = shared.lock_runtime();
        let stopped = runtime.pop_binary_event().expect("the stop");
        assert_eq!(parse_packet_header(&stopped).2, SECTION_STOPPED);
        assert!(runtime.pop_binary_event().is_none());
    }

    /// The diagnostics log's lines for the error `message`.
    fn logged_error(message: &str) -> Vec<String> {
        crate::frontend_bridge::test_log::lines_containing(&format!(
            "[ferrous] [playback] error: {message}"
        ))
    }

    #[test]
    fn errors_of_the_shutdown_the_ui_never_takes_are_logged_once_at_teardown() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        // As the backend's shutdown sends them: after the UI stopped
        // taking events, so it never shows or logs them.
        for message in ["shown teardown error", "unshown teardown error"] {
            event_tx
                .send(BridgeEvent::Error(BridgeError::error(
                    ErrorCategory::Playback,
                    message,
                )))
                .unwrap();
        }
        event_tx.send(BridgeEvent::Stopped).unwrap();

        run_ffi_relay_loop(Arc::clone(&shared), event_rx);
        // The UI took the first before it stopped polling, and logs it.
        let taken = shared.lock_runtime().pop_binary_event().expect("an error");
        assert_eq!(
            error_message(&taken).as_deref(),
            Some("shown teardown error")
        );
        assert!(logged_error("unshown teardown error").is_empty());

        drop(shared);

        assert!(logged_error("shown teardown error").is_empty());
        assert_eq!(
            logged_error("unshown teardown error"),
            vec!["[ferrous] [playback] error: unshown teardown error".to_string()]
        );
    }

    #[test]
    fn errors_a_stopped_relay_never_took_are_logged_once() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        event_tx
            .send(BridgeEvent::Error(BridgeError::error(
                ErrorCategory::Playback,
                "error behind the stop",
            )))
            .unwrap();
        event_tx.send(BridgeEvent::Stopped).unwrap();
        // Told to stop before it took them, as when the bridge thread
        // outlived its shutdown timeout.
        shared.request_stop();

        run_ffi_relay_loop(Arc::clone(&shared), event_rx);
        assert!(shared.lock_runtime().pop_binary_event().is_none());
        drop(shared);

        assert_eq!(
            logged_error("error behind the stop"),
            vec!["[ferrous] [playback] error: error behind the stop".to_string()]
        );
    }

    #[test]
    fn a_bridge_failure_reaches_the_ui_as_a_stop_with_its_reason() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        event_tx.send(BridgeEvent::Failed("why".into())).unwrap();

        run_ffi_relay_loop(Arc::clone(&shared), event_rx);

        assert!(shared.stop_requested.load(Ordering::Relaxed));
        let mut runtime = shared.lock_runtime();
        let failure = runtime.pop_binary_event().expect("the failure");
        assert_eq!(failure_message(&failure).as_deref(), Some("why"));
        assert!(runtime.pop_binary_event().is_none());
        drop(event_tx);
    }

    /// How often the thread at `task`, `/proc/<pid>/task/<tid>`, has
    /// given up the CPU to wait.
    fn voluntary_switches(task: &std::path::Path) -> u64 {
        let status = std::fs::read_to_string(task.join("status")).expect("thread status");
        status
            .lines()
            .find_map(|line| line.strip_prefix("voluntary_ctxt_switches:"))
            .and_then(|count| count.trim().parse().ok())
            .expect("voluntary context switches")
    }

    #[test]
    fn the_idle_relay_sleeps_until_an_event_or_a_stop() {
        let shared = relay_shared();
        let (event_tx, event_rx) = crossbeam_channel::bounded(4);
        let (task_tx, task_rx) = crossbeam_channel::bounded(1);
        let relay = {
            let shared = Arc::clone(&shared);
            thread::spawn(move || {
                task_tx
                    .send(std::fs::read_link("/proc/thread-self").expect("thread-self"))
                    .unwrap();
                run_ffi_relay_loop(shared, event_rx);
            })
        };
        let task = std::path::Path::new("/proc").join(task_rx.recv().unwrap());
        thread::sleep(Duration::from_millis(100));
        let before = voluntary_switches(&task);
        thread::sleep(Duration::from_millis(600));
        let woken = voluntary_switches(&task) - before;
        assert!(woken <= 1, "the idle relay woke {woken} times in 600 ms");

        // An event wakes it.
        event_tx.send(BridgeEvent::Error("wake".into())).unwrap();
        let deadline = Instant::now() + Duration::from_secs(2);
        while shared.lock_runtime().pop_binary_event().is_none() {
            assert!(Instant::now() < deadline, "the event was not relayed");
            thread::sleep(Duration::from_millis(1));
        }
        // So does a stop, while the bridge still runs.
        shared.request_stop();
        relay.join().unwrap();
        assert!(
            shared.lock_runtime().pop_binary_event().is_none(),
            "a stop is not a failure"
        );
        drop(event_tx);
    }

    #[test]
    fn a_panicking_ffi_call_returns_its_error_value_and_the_next_call_works() {
        let handle = ffi_bridge_create();
        assert!(!handle.is_null());
        let snapshot = encode_command(33, &[]);

        test_hooks::panic_at("ferrous_ffi_bridge_send_binary");
        assert!(!ffi_send_binary(handle, &snapshot));
        assert!(ffi_send_binary(handle, &snapshot));

        // A panic while the runtime is locked poisons its mutex, and the
        // next call repairs it.
        test_hooks::panic_at("send_binary:locked");
        assert!(!ffi_send_binary(handle, &snapshot));
        assert!(ffi_send_binary(handle, &snapshot));
        // SAFETY: `handle` is live until it is destroyed below.
        let bridge = unsafe { &*handle };
        assert!(!bridge.shared.runtime.is_poisoned());
        assert!(ffi_wait_for_mask(handle, SECTION_PLAYBACK, Duration::from_secs(4)).is_some());

        test_hooks::panic_at("ferrous_ffi_bridge_pop_binary_event");
        let mut len = 7_usize;
        // SAFETY: `handle` is live and `len` is writable.
        let ptr = unsafe { ferrous_ffi_bridge_pop_binary_event(handle, &raw mut len) };
        assert!(ptr.is_null());
        assert_eq!(len, 0);

        assert!(ffi_send_binary(handle, &encode_command(34, &[])));
        let _ = ffi_wait_for_mask(handle, SECTION_STOPPED, Duration::from_secs(3));
        // SAFETY: `handle` came from `ferrous_ffi_bridge_create` and is not used again.
        unsafe { ferrous_ffi_bridge_destroy(handle) };
    }

    fn ffi_tag_editor_load(request: &[u8]) -> Option<serde_json::Value> {
        let mut len = 0_usize;
        // SAFETY: `request` is readable and `len` writable during the call.
        let ptr =
            unsafe { ferrous_ffi_tag_editor_load(request.as_ptr(), request.len(), &raw mut len) };
        if ptr.is_null() {
            return None;
        }
        // SAFETY: The call handed out `len` bytes at `ptr`, which are freed
        // once below.
        let bytes = unsafe { std::slice::from_raw_parts(ptr, len) }.to_vec();
        // SAFETY: `ptr` and `len` came from the load and are not used again.
        unsafe { ferrous_ffi_tag_editor_free_buffer(ptr, len) };
        Some(serde_json::from_slice(&bytes).expect("JSON response"))
    }

    #[test]
    fn a_file_that_panics_the_tag_reader_fails_alone_in_the_tag_editor() {
        use crate::vorbis_comment_scan::fixtures::{comment_block, flac};

        let dir = std::env::temp_dir().join(format!("ferrous-ffi-coverart-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("create test dir");
        let broken = dir.join("broken.flac");
        let good = dir.join("good.flac");
        std::fs::write(&broken, panic_guard::fixtures::short_coverart_flac()).expect("write");
        std::fs::write(&good, flac(&[&comment_block(&[b"TITLE=Fine"])])).expect("write");
        let request = serde_json::to_vec(&[&broken, &good]).expect("request");

        let response = ffi_tag_editor_load(&request).expect("a response");

        let rows = response["rows"].as_array().expect("rows");
        assert_eq!(rows.len(), 1, "{response}");
        assert_eq!(rows[0]["title"], "Fine");
        let failures = response["failures"].as_array().expect("failures");
        assert_eq!(failures.len(), 1, "{response}");
        assert_eq!(failures[0]["path"], broken.to_str().expect("UTF-8 path"));
        assert_eq!(failures[0]["code"], "readTags");
        let error = failures[0]["error"].as_str().expect("error");
        assert!(error.contains("malformed tag data"), "{error}");
        let _ = std::fs::remove_dir_all(dir);
    }

    unsafe extern "C" fn never_cancelled(_: *const std::ffi::c_void) -> bool {
        false
    }

    unsafe extern "C" fn always_cancelled(_: *const std::ffi::c_void) -> bool {
        true
    }

    fn ffi_properties_load(
        request: &[u8],
        cancelled: unsafe extern "C" fn(*const std::ffi::c_void) -> bool,
    ) -> Option<serde_json::Value> {
        let mut len = 0_usize;
        // SAFETY: `request` is readable and `len` writable during the call,
        // and the callback ignores its context.
        let ptr = unsafe {
            ferrous_ffi_properties_load(
                request.as_ptr(),
                request.len(),
                &raw mut len,
                cancelled,
                std::ptr::null(),
            )
        };
        if ptr.is_null() {
            return None;
        }
        // SAFETY: The call handed out `len` bytes at `ptr`, which are freed
        // once below.
        let bytes = unsafe { std::slice::from_raw_parts(ptr, len) }.to_vec();
        // SAFETY: `ptr` and `len` came from the load and are not used again.
        unsafe { ferrous_ffi_tag_editor_free_buffer(ptr, len) };
        Some(serde_json::from_slice(&bytes).expect("JSON response"))
    }

    #[test]
    fn properties_answer_for_a_missing_file_and_a_malformed_request() {
        let missing = crate::paths::test_root().join("ffi-properties-missing.flac");
        let request = serde_json::json!({
            "items": [{ "kind": "track", "path": missing.to_string_lossy() }]
        });
        let response = ffi_properties_load(request.to_string().as_bytes(), never_cancelled)
            .expect("a response");
        assert_eq!(response["kind"], "track", "{response}");
        assert_eq!(response["failure"]["reason"], "missing", "{response}");
        assert_eq!(response["fileName"], "ffi-properties-missing.flac");

        let response = ffi_properties_load(b"{}", never_cancelled).expect("a response");
        let error = response["error"].as_str().expect("an error");
        assert!(error.contains("invalid properties request"), "{error}");
    }

    #[test]
    fn a_cancelled_properties_summary_answers_with_nothing() {
        let request = serde_json::json!({ "items": [{ "kind": "library" }] });
        assert!(ffi_properties_load(request.to_string().as_bytes(), always_cancelled).is_none());
    }

    #[test]
    fn a_panic_in_a_tag_editor_request_answers_with_an_error() {
        test_hooks::panic_at("tag_editor_request");
        let response = ffi_tag_editor_load(b"[]").expect("an error response");
        let error = response["error"].as_str().expect("error");
        assert!(
            error.contains("test panic at tag_editor_request"),
            "{error}"
        );

        test_hooks::panic_at("ferrous_ffi_tag_editor_load");
        assert!(ffi_tag_editor_load(b"[]").is_none());

        let response = ffi_tag_editor_load(b"[]").expect("a response");
        assert!(response["error"].is_null(), "{response}");
    }

    struct DecodedSnapshotForTest {
        channel_levels: Vec<u8>,
        channel_pans: Vec<i8>,
        pan_channels: u8,
        automatic_mogg: bool,
        playback_muted_channels_mask: u64,
        playback_soloed_channels_mask: u64,
        playback_track_token: u64,
        playback_seek_serial: u64,
        playback_seek_landed_serial: u64,
        playback_position: f64,
        playback_position_sampled_at_ns: u64,
        playback_position_advancing: bool,
        playback_play_serial: u64,
        audio_track: u32,
        scrub: Option<(u64, f64)>,
        stop_after_current: bool,
        settings_channel_buttons_visibility: u8,
    }

    fn decode_binary_snapshot_for_test(data: &[u8]) -> DecodedSnapshotForTest {
        let mut result = DecodedSnapshotForTest {
            channel_levels: Vec::new(),
            channel_pans: Vec::new(),
            pan_channels: 0,
            automatic_mogg: false,
            playback_muted_channels_mask: 0,
            playback_soloed_channels_mask: 0,
            playback_track_token: 0,
            playback_seek_serial: 0,
            playback_seek_landed_serial: 0,
            playback_position: 0.0,
            playback_position_sampled_at_ns: 0,
            playback_position_advancing: false,
            playback_play_serial: 0,
            audio_track: 0,
            scrub: None,
            stop_after_current: false,
            settings_channel_buttons_visibility: 1,
        };
        // Skip 12-byte header (magic 4 + total_len 4 + section_mask 2 + reserved 2).
        let section_mask = u16::from_le_bytes([data[8], data[9]]);
        let mut offset = 12;
        if section_mask & SECTION_PLAYBACK != 0 {
            // Playback section present — parse field-by-field in encoding order.
            let section_len =
                u32::from_le_bytes(data[offset..offset + 4].try_into().unwrap()) as usize;
            offset += 4;
            let s = &data[offset..offset + section_len];
            let mut p = 0;
            p += 1; // u8   state
            result.playback_position = f64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8; // f64  position
            p += 8; // f64  duration
            p += 4; // f32  volume
            p += 1; // u8   repeat_mode
            p += 1; // u8   shuffle
            p += 4; // i32  queue_index
            let path_len = u32::from_le_bytes(s[p..p + 4].try_into().unwrap()) as usize;
            p += 4 + path_len; // skip path bytes
            result.playback_muted_channels_mask =
                u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_soloed_channels_mask =
                u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_track_token = u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_seek_serial = u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_seek_landed_serial =
                u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_position_sampled_at_ns =
                u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            result.playback_position_advancing = match s[p] {
                0 => false,
                1 => true,
                other => panic!("advancing flag {other}"),
            };
            p += 1;
            result.playback_play_serial = u64::from_le_bytes(s[p..p + 8].try_into().unwrap());
            p += 8;
            // The applied ReplayGain: its source, three gains, whether the
            // peak limited it, the gain Auto chose, and its track.
            p += 1 + 12 + 1 + 1 + 8;
            result.stop_after_current = s[p] != 0;
            p += 1;
            if p < section_len {
                result.audio_track = read_u32(s, &mut p);
            }
            if p < section_len {
                let id = read_u64(s, &mut p);
                let rate = read_f64(s, &mut p);
                result.scrub = (id != 0).then_some((id, rate));
            }
            if p < section_len {
                let count = usize::from(s[p]);
                p += 1;
                result.channel_levels = s[p..p + count].to_vec();
                p += count;
            }
            if p < section_len {
                result.automatic_mogg = s[p] == 1;
                p += 1;
            }
            if p < section_len {
                result.pan_channels = s[p];
                let count = usize::from(s[p + 1]);
                p += 2;
                result.channel_pans = s[p..p + count]
                    .iter()
                    .map(|pan| pan.cast_signed())
                    .collect();
                p += count;
            }
            assert_eq!(p, section_len);
            offset += section_len;
        }
        // Skip remaining sections before settings.  Sections appear in
        // encoding order: playback (already consumed), [queue if present],
        // library_meta, metadata — then settings.
        let sections_before_settings: &[u16] =
            &[SECTION_QUEUE, SECTION_LIBRARY_META, SECTION_METADATA];
        for &bit in sections_before_settings {
            if section_mask & bit != 0 {
                let section_len =
                    u32::from_le_bytes(data[offset..offset + 4].try_into().unwrap()) as usize;
                offset += 4 + section_len;
            }
        }
        // Settings section (SECTION_SETTINGS).
        if section_mask & SECTION_SETTINGS != 0 {
            let section_len =
                u32::from_le_bytes(data[offset..offset + 4].try_into().unwrap()) as usize;
            offset += 4;
            let s = &data[offset..offset + section_len];
            // Settings encoding order: volume(4) + fft_size(4) + view_mode(1)
            // + db_range(4) + log_scale(1) + show_fps(1) + library_sort_mode(4)
            // + system_media_controls(1) + viewer_fullscreen(1)
            // + display_mode(1) + crosshair(1) + scale(1)
            // + channel_buttons_visibility(1) + spectrogram_zoom_enabled(1)
            // + prevent_display_sleep_in_fullscreen(1)
            let p = 4 + 4 + 1 + 4 + 1 + 1 + 4 + 1 + 1 + 1 + 1 + 1;
            result.settings_channel_buttons_visibility = s[p];
        }
        result
    }

    #[test]
    fn mogg_mode_is_scoped_to_a_track_and_independent_of_levels() {
        for (token, mode, valid) in [(0_u64, 0, false), (7, 0, true), (7, 1, true), (7, 2, false)] {
            let mut payload = token.to_le_bytes().to_vec();
            payload.push(mode);
            assert_eq!(
                parse_binary_command(&encode_command(101, &payload)).is_ok(),
                valid
            );
        }
        let mut snapshot = sample_snapshot();
        snapshot.playback.mogg_mode = crate::playback::MoggChannelMode::Automatic;
        for levels in [vec![], vec![0, 12]] {
            snapshot.playback.channel_levels = levels.clone().into();
            let decoded = decode_binary_snapshot_for_test(&encode_binary_snapshot(&snapshot, None));
            assert!(decoded.automatic_mogg);
            assert_eq!(decoded.channel_levels, levels);
        }
    }

    #[test]
    fn pan_protocol_validates_edits_and_carries_bypassed_pans() {
        let mut payload = 7_u64.to_le_bytes().to_vec();
        assert!(parse_binary_command(&encode_command(103, &payload)).is_ok());
        assert!(parse_binary_command(&encode_command(103, &[0; 8])).is_err());
        for (index, pan, valid) in [
            (63, -100_i8, true),
            (64, 0, false),
            (0, 101, false),
            (1, -101, false),
        ] {
            payload.truncate(8);
            payload.extend([index, pan.cast_unsigned()]);
            assert_eq!(
                parse_binary_command(&encode_command(102, &payload)).is_ok(),
                valid
            );
        }
        let mut snapshot = sample_snapshot();
        for (available, pans) in [(10, vec![]), (10, vec![-100, 100]), (0, vec![50])] {
            snapshot.playback.channel_pans = pans.clone().into();
            snapshot.playback.stereo_mix = if available == 0 {
                crate::playback::StereoMix::None
            } else {
                crate::playback::StereoMix::Unpositioned(available)
            };
            let decoded = decode_binary_snapshot_for_test(&encode_binary_snapshot(&snapshot, None));
            assert_eq!(decoded.pan_channels, available);
            assert_eq!(decoded.channel_pans, pans);
        }
    }

    #[test]
    fn channel_level_protocol_is_bounded_and_independent_of_scrubbing() {
        let mut payload = 7_u64.to_le_bytes().to_vec();
        assert!(parse_binary_command(&encode_command(100, &payload)).is_ok());
        for (index, level, valid) in [(63, 121, true), (64, 0, false), (0, 122, false)] {
            payload.truncate(8);
            payload.extend([index, level]);
            assert_eq!(
                parse_binary_command(&encode_command(99, &payload)).is_ok(),
                valid
            );
        }
        let mut snapshot = sample_snapshot();
        snapshot.playback.channel_levels = vec![0, 12, 121].into();
        for id in [0, 5] {
            snapshot.playback.scrub_id = id;
            let decoded = decode_binary_snapshot_for_test(&encode_binary_snapshot(&snapshot, None));
            assert_eq!(decoded.channel_levels, [0, 12, 121]);
            assert_eq!(decoded.scrub.is_some(), id != 0);
        }
    }

    #[test]
    fn snapshot_encodes_muted_channels_mask() {
        let mut snapshot = sample_snapshot();
        snapshot.playback.muted_channels_mask = 0b101; // channels 0 and 2 muted
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.playback_muted_channels_mask, 0b101);
    }

    #[test]
    fn snapshot_encodes_every_soloed_channel() {
        // Bits past 8 channels, and the last one of the mask.
        let mask = (1 << 63) | (1 << 9) | 0b101;
        let mut snapshot = sample_snapshot();
        snapshot.playback.soloed_channels_mask = mask;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.playback_soloed_channels_mask, mask);
    }

    #[test]
    fn snapshot_encodes_track_token() {
        let mut snapshot = sample_snapshot();
        snapshot.playback.track_token = u64::MAX - 1;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.playback_track_token, u64::MAX - 1);
        assert_eq!(decoded.playback_soloed_channels_mask, 0);
    }

    #[test]
    fn snapshot_encodes_play_serial() {
        let mut snapshot = sample_snapshot();
        snapshot.play_serial = u64::MAX - 4;
        snapshot.playback.stop_after_current = true;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.playback_play_serial, u64::MAX - 4);
        assert!(decoded.stop_after_current);
        assert_eq!(decoded.playback_track_token, 7);
        assert!(decoded.playback_position_advancing);
    }

    #[test]
    fn snapshot_encodes_seek_serials() {
        let mut snapshot = sample_snapshot();
        snapshot.playback.seek_serial = u64::MAX - 2;
        snapshot.playback.seek_landed_serial = u64::MAX - 3;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.playback_track_token, 7);
        assert_eq!(decoded.playback_seek_serial, u64::MAX - 2);
        assert_eq!(decoded.playback_seek_landed_serial, u64::MAX - 3);
    }

    #[test]
    fn snapshot_encodes_the_raw_position_with_its_sample_time() {
        let mut snapshot = sample_snapshot();
        snapshot.playback.position = Duration::from_micros(12_345_678);
        snapshot.playback.position_sampled_at = MonotonicTime::from_nanos(u64::MAX - 4);
        for advancing in [false, true] {
            snapshot.playback.position_advancing = advancing;
            let encoded = encode_binary_snapshot(&snapshot, None);
            let decoded = decode_binary_snapshot_for_test(&encoded);
            assert!((decoded.playback_position - 12.345_678).abs() < 1e-9);
            assert_eq!(decoded.playback_position_sampled_at_ns, u64::MAX - 4);
            assert_eq!(decoded.playback_position_advancing, advancing);
            assert!(decoded.scrub.is_none());
            assert_eq!(decoded.playback_seek_landed_serial, 2);
        }
        snapshot.playback.position_advancing = false;
        snapshot.playback.scrub_id = 9;
        snapshot.playback.scrub_rate = -0.5;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.scrub, Some((9, -0.5)));
        assert_eq!(decoded.audio_track, 0);
        snapshot.playback.audio_track = 2;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.audio_track, 2);
        assert_eq!(decoded.scrub, Some((9, -0.5)));
    }

    #[test]
    fn snapshot_encodes_channel_buttons_visibility() {
        let mut snapshot = sample_snapshot();
        snapshot.settings.display.channel_buttons_visibility = 2;
        let encoded = encode_binary_snapshot(&snapshot, None);
        let decoded = decode_binary_snapshot_for_test(&encoded);
        assert_eq!(decoded.settings_channel_buttons_visibility, 2);
    }
}
