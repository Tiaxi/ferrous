use std::collections::{HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{
    atomic::{fence, AtomicBool, AtomicU32, AtomicU64, Ordering},
    Arc, Condvar, Mutex, MutexGuard, OnceLock, PoisonError,
};
use std::time::{Duration, Instant};

use anyhow::{anyhow, Context};
use crossbeam_channel::{bounded, unbounded, Receiver, Sender};
use gst::prelude::*;
use gstreamer as gst;
use gstreamer_base as gst_base;
use gstreamer_base::prelude::BaseParseExt;
use gstreamer_pbutils as gst_pbutils;

use crate::analysis::AnalysisCommand;
#[cfg(feature = "profiling-logs")]
use crate::profile_logging::heartbeat_trace_enabled;
use crate::raw_audio::{
    configure_raw_surround_decoding, index_raw_ac3_frames, install_raw_surround_source_probe,
    is_dts_file, is_raw_surround_file, prepare_and_report_ac3_frames,
};

use super::channel_mix::ChannelMix;
use super::clock::{self, MonotonicClock, MonotonicTime};
use super::file_source::{opened_file_upstream, Releases};
use super::gain_stage::GainStage;
use super::output_device::pulse::{Monitor, Routing};
use super::parsebin_stall;
use super::queue::{
    same_audio_extension, CancelledAdvance, CommittedAdvance, GaplessQueue, Handoff, ManualMove,
};
use super::seek_locate::{Located, LocatedFrame, SeekLocator};
use super::source_activation::SourceActivation;
use super::stream_volume::{self, StreamVolumeChange, StreamVolumeReport, StreamVolumeWatch};
use super::{
    play_next, EngineExit, FileStamp, PathRenames, PlayNextRestore, PlaybackCommand, PlaybackError,
    PlaybackErrorOutcome, PlaybackEvent, PlaybackSnapshot, PlaybackState, RepeatMode,
    ReplayGainReport, TrackChangeKind, TrackPick,
};
use super::{scrub, Recording, ScrubCommand};
use super::{AudioDevice, AudioOutput};
use crate::file_identity::{self, file_id, FileId, ResolvedPath, WatchedFile};

/// Tracks that may fail in a row before playback stops. A track that plays
/// to its end, or a command that starts or navigates playback, ends a run
/// of failures.
const MAX_CONSECUTIVE_FAILURES: u32 = 5;

/// Why a file whose stream a `parsebin` held twice failed.
const STALLED_STREAM_DETAIL: &str =
    "playback could not start: GStreamer stalled twice while opening it";

/// A current track whose file the pipeline found missing when it opened it.
#[derive(Debug, Clone)]
struct MissingTrack {
    /// The track's path, which follows renames.
    path: PathBuf,
    /// The track's queue row.
    index: usize,
    /// Whether the track was started to play rather than paused.
    play: bool,
}

/// A file that the pipeline opened for a track that a rename moved.
#[derive(Debug)]
struct RenamedInput {
    /// Place of the track in the pipeline's play order; see
    /// `StreamDurations`.
    position: usize,
    /// Serial number of the track's stream.
    serial: u64,
    /// The track's new path.
    path: PathBuf,
    /// What the pipeline found when it opened the track's old path, as the
    /// app's saves replaced it since; see `OpenedStream`.
    found: Option<FileId>,
}

impl RenamedInput {
    /// Whether the pipeline opened the old path after the rename, and so
    /// reads another file or none instead of the track's, given `file`,
    /// the file at the new path. A track whose new path names no file
    /// either is left to fail or to be renamed again.
    fn misread(&self, file: Option<FileId>) -> bool {
        file.is_some_and(|file| self.found != Some(file))
    }
}

/// A plugin that the pipeline reported missing in the current run.
#[derive(Debug, Clone)]
struct MissingPlugin {
    /// The file whose input needs the plugin, when the message tells.
    file: Option<PathBuf>,
    /// Description such as "FLAC decoder".
    description: String,
}

#[cfg(any(test, feature = "profiling-logs"))]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct GstPositionTrace {
    previous: i128,
    current: i128,
    delta: i128,
    jumped_backward: bool,
}

#[cfg(any(test, feature = "profiling-logs"))]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct GstClockTrace {
    current_state: gst::State,
    pending_state: gst::State,
    running: i128,
    clock: i128,
    base: i128,
}

#[cfg(feature = "profiling-logs")]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct RecentSeekTrace {
    target: i128,
    since_issue: i128,
    since_release: i128,
}

#[cfg(any(test, feature = "profiling-logs"))]
fn duration_ms_i128(value: Duration) -> i128 {
    i128::try_from(value.as_millis()).unwrap_or(i128::MAX)
}

#[cfg(any(test, feature = "profiling-logs"))]
fn clock_time_ms_i128(value: Option<gst::ClockTime>) -> i128 {
    value.map_or(-1, |time| i128::from(time.mseconds()))
}

#[cfg(any(test, feature = "profiling-logs"))]
fn gst_position_trace(previous: Duration, current: Duration) -> GstPositionTrace {
    let previous_ms = duration_ms_i128(previous);
    let current_ms = duration_ms_i128(current);
    let delta_ms = current_ms - previous_ms;
    GstPositionTrace {
        previous: previous_ms,
        current: current_ms,
        delta: delta_ms,
        jumped_backward: delta_ms <= -1_000,
    }
}

#[cfg(any(test, feature = "profiling-logs"))]
fn gst_clock_trace(
    current_state: gst::State,
    pending_state: gst::State,
    running_time: Option<gst::ClockTime>,
    clock_time: Option<gst::ClockTime>,
    base_time: Option<gst::ClockTime>,
) -> GstClockTrace {
    GstClockTrace {
        current_state,
        pending_state,
        running: clock_time_ms_i128(running_time),
        clock: clock_time_ms_i128(clock_time),
        base: clock_time_ms_i128(base_time),
    }
}

#[cfg(feature = "profiling-logs")]
fn recent_seek_trace(
    target: Option<Duration>,
    since_issue: Option<Duration>,
    since_release: Option<Duration>,
) -> RecentSeekTrace {
    RecentSeekTrace {
        target: target.map_or(-1, duration_ms_i128),
        since_issue: since_issue.map_or(-1, duration_ms_i128),
        since_release: since_release.map_or(-1, duration_ms_i128),
    }
}

/// When a gapless successor starts: where the previous track ends, after
/// the last sample of that track, which advanced and lasts `duration`, or
/// at `now` if it has ended already.
fn gapless_successor_start(
    previous_position: Duration,
    previous_sampled_at: MonotonicTime,
    duration: Duration,
    now: MonotonicTime,
) -> MonotonicTime {
    let remaining = duration.saturating_sub(previous_position);
    now.max(previous_sampled_at.saturating_add(remaining))
}

/// An item that reaches the output, in stream order.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum OutputItem {
    /// The start of a stream of the group, if it has one.
    StreamStart(Option<gst::GroupId>),
    Segment,
    /// A buffer or another serialized event.
    Other,
}

/// Which stream's segment the output applies. A position query answers on
/// that stream's timeline.
///
/// The output reports the start of a stream, which the pipeline posts as
/// `stream-start`, before the stream's segment reaches it, and a starved
/// streaming thread can take a while in between. A gapless successor
/// starts at the output while the previous stream still plays, so until
/// then a query answers on the previous stream's timeline: the successor
/// would show the end of the previous track, such as the previous pass of
/// a Repeat-One replay. The other way round, the output can apply the
/// successor's segment before the engine has seen the successor start, and
/// a query shows the previous track at the successor's start.
///
/// A probe on the output's sink pad sees each item before the output
/// handles it, and the output handles an item before the next one of its
/// stream reaches it. So the output may apply a segment from when the
/// probe sees it, and does once the probe sees the next item. Streams are
/// told apart by group: each file that the pipeline plays gets a new one,
/// also the same file again.
#[derive(Debug, Default)]
struct OutputSegments(Mutex<OutputSegmentState>);

/// The segment that the output applies, as far as its probe can tell.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum OutputSegment {
    /// The segment of a stream of the group, or of a stream without one or
    /// before any.
    Of(Option<gst::GroupId>),
    /// The segment of another stream has reached the output, which may
    /// have applied it or not.
    Changing,
}

#[derive(Debug, Default)]
struct OutputSegmentState {
    /// Group of the stream that started at the output last.
    started: Option<gst::GroupId>,
    /// Whether the segment of that stream has reached the output.
    segment_arrived: bool,
    /// Group of the stream whose segment the output has applied.
    applied: Option<gst::GroupId>,
}

impl OutputSegments {
    /// Follow the segments that `output`, the element that plays the audio,
    /// applies. Of an output without a sink pad, no segment is known, and
    /// positions are taken as the pipeline reports them.
    fn observe(output: &gst::Element) -> Arc<Self> {
        let segments = Arc::new(Self::default());
        let Some(pad) = output.static_pad("sink") else {
            return segments;
        };
        let observed = Arc::downgrade(&segments);
        pad.add_probe(
            gst::PadProbeType::BUFFER
                | gst::PadProbeType::BUFFER_LIST
                | gst::PadProbeType::EVENT_DOWNSTREAM,
            move |_, info| {
                let item = match &info.data {
                    Some(gst::PadProbeData::Event(event)) => match event.view() {
                        gst::EventView::StreamStart(start) => {
                            OutputItem::StreamStart(start.group_id())
                        }
                        gst::EventView::Segment(_) => OutputItem::Segment,
                        // Out of stream order, such as the start of a flush.
                        _ if !event.is_serialized() => return gst::PadProbeReturn::Ok,
                        _ => OutputItem::Other,
                    },
                    Some(gst::PadProbeData::Buffer(_) | gst::PadProbeData::BufferList(_)) => {
                        OutputItem::Other
                    }
                    _ => return gst::PadProbeReturn::Ok,
                };
                if let Some(segments) = observed.upgrade() {
                    segments.reach(item);
                }
                gst::PadProbeReturn::Ok
            },
        );
        segments
    }

    /// Account for `item` reaching the output, which has handled the items
    /// before it.
    fn reach(&self, item: OutputItem) {
        let Ok(mut state) = self.0.lock() else {
            return;
        };
        if std::mem::take(&mut state.segment_arrived) {
            state.applied = state.started;
        }
        match item {
            OutputItem::StreamStart(group) => state.started = group,
            OutputItem::Segment => state.segment_arrived = true,
            OutputItem::Other => {}
        }
    }

    /// The segment that the output applies now.
    fn applied(&self) -> OutputSegment {
        let Ok(state) = self.0.lock() else {
            return OutputSegment::Of(None);
        };
        if state.segment_arrived && state.started != state.applied {
            OutputSegment::Changing
        } else {
            OutputSegment::Of(state.applied)
        }
    }
}

/// A position to seek the current track to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct SeekTarget {
    position: Duration,
    /// Serial of the newest `Seek` command that this seek carries out, or
    /// 0 for a seek the engine makes to restart the track where it plays,
    /// or for a [`PlaybackCommand::Cue`].
    serial: u64,
    /// Whether this is a [`PlaybackCommand::Cue`], which reports where it
    /// landed although it takes no serial.
    cue: bool,
}

/// Progress of a pipeline run that restarts the current track for a seek.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum RunRestart {
    /// The pipeline must start a new run before it takes the queued seek,
    /// because it was given a successor that has been dropped since.
    Required,
    /// Waiting for the new run to preroll before it is given the seek.
    Prerolling,
    /// The run waits for the seek to land before it may play. A paused
    /// run parking a scrub also waits here, even without a new preroll.
    Seeking,
}

/// How the output comes up to the volume.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum OutputRise {
    /// At the volume, or fading to it after a volume change.
    Steady,
    /// Silenced for a new pipeline run or a restart, and silent until that
    /// run plays: no fade steps it up while the run prerolls, so the buffer
    /// it prerolls is not held at a partial gain. The run then plays at
    /// once, or fades in from silence; see `begin_track_start` and
    /// `begin_startup_ramp`.
    Silenced,
    /// Silenced, as `Silenced`, and playing once the run has prerolled:
    /// Play came before the output had picked its sink, so whether the
    /// volume reaches the buffer the run prerolls was not known yet; see
    /// `play`.
    SilencedUntilPreroll,
    /// Fading in from silence, with the fade-in of a start.
    StartupFade,
}

struct GstPlaybackRuntime {
    scrub: Option<scrub::Session>,
    scrub_sink: String,
    playbin: gst::Element,
    monitor: Option<Monitor>,
    output_sink: Option<gst::Element>,
    routing: Routing,
    /// Shared with the about-to-finish callback, which hands a successor
    /// to playbin while it holds this lock. Lock order: this lock, then
    /// `stream_durations`. Apart from that handover, never call into
    /// `GStreamer` while holding either lock: playbin can wait for a
    /// streaming thread that waits for the lock.
    queue_state: Arc<Mutex<GaplessQueue>>,
    analysis_tx: Sender<AnalysisCommand>,
    /// Local counter for generating unique track tokens (waveform jobs,
    /// track-changed events).  Always incremented, even for gapless.
    track_token_counter: u64,
    marker_play_counter: u64,
    event_tx: Sender<PlaybackEvent>,
    snapshot: PlaybackSnapshot,
    /// Linear gain for the requested volume level (`snapshot.volume`).
    target_volume: f32,
    /// Linear gain currently set on playbin.
    applied_volume: f32,
    /// How the output comes up to the volume.
    output_rise: OutputRise,
    /// Silence still to hold before the fade-in of an AC3/DTS track start.
    /// It counts down only while the pipeline plays.
    startup_ramp_hold_left: Option<Duration>,
    /// Time of the previous step of a fade or silence hold; `None` while
    /// neither runs.
    volume_ramp_tick_at: Option<Instant>,
    /// Tells the engine's writes of the stream volume from changes made
    /// elsewhere, such as in Plasma's volume applet, to an output that
    /// controls the volume of its stream; see `stream_volume`.
    stream_volume: Arc<StreamVolumeWatch>,
    /// What the output's sinks read when they told of a change of their
    /// stream's volume or mute.
    stream_volume_rx: Receiver<StreamVolumeReport>,
    /// Whether the stream was muted elsewhere. The user's volume is shown
    /// as 0 meanwhile; the stream keeps its volume, which an unmute
    /// elsewhere brings back. A volume the user sets in the app unmutes it.
    stream_muted: bool,
    /// Number of `SetVolume` commands handled, which a
    /// [`PlaybackEvent::OutsideVolume`] tells.
    volume_commands: u64,
    buffering_active: bool,
    /// Number of `Seek` commands received, which numbers each seek.
    seek_requests: u64,
    /// The newest seek that the pipeline has not been given yet.
    queued_seek: Option<SeekTarget>,
    /// The seek the pipeline was given, until it reports `async-done`.
    seek_in_flight: Option<SeekTarget>,
    /// Finds the frames that FLAC seeks start from.
    locator: SeekLocator,
    /// Numbers the locator's requests and cancellations.
    locate_generation: u64,
    /// The request for the frame of the queued seek's target that waits
    /// for its answer, and that target.
    locating: Option<(u64, Duration)>,
    /// The frame found for a target, or `None` within if none was found.
    located: Option<(Duration, Option<LocatedFrame>)>,
    /// The locator's answers.
    located_rx: Receiver<Located>,
    /// The FLAC parsers of the pipeline, which a located frame is added to.
    flac_parsers: Arc<Mutex<Vec<gst::glib::WeakRef<gst::Element>>>>,
    /// A new pipeline run for the queued seek. The run prerolls in Paused
    /// and plays once the seek has landed, if playback is playing then.
    restart: Option<RunRestart>,
    /// Shared with the parser probes, which hold the end of each stream
    /// while a seek is prepared.
    stream_ends: Arc<Mutex<StreamEndHold>>,
    last_seek_issued_at: Option<Instant>,
    last_seek_released_at: Option<Instant>,
    last_seek_target: Option<Duration>,
    /// Time stamps the position samples in the snapshot.
    clock: MonotonicClock,
    /// Shared with a probe on the output's sink pad, which tells whose
    /// position a position query answers. Of an output that is not
    /// observed, no segment is known.
    output_segments: Arc<OutputSegments>,
    /// The next `stream-start` belongs to the track the pipeline was last
    /// started with, not to a staged successor.
    awaiting_run_stream_start: bool,
    /// Group of the last `stream-start`. Chained streams within one file
    /// share their group; each file the pipeline starts gets a new one.
    last_stream_group: Option<gst::GroupId>,
    /// Shared with the about-to-finish callback and the parser probes.
    stream_durations: Arc<Mutex<StreamDurations>>,
    /// Set when the pipeline is set playing, or a restarted run prerolls.
    /// Cleared when the bus handler sees `StateChanged(_, Playing)` for
    /// the playbin.  Used by `poll()` to detect stuck state transitions.
    /// A seek in flight holds the pipeline back from Playing, so the wait
    /// starts over once the seek has landed.
    playing_state_requested_at: Option<Instant>,
    /// How long the pipeline may take to reach Playing:
    /// `PLAYING_STATE_TIMEOUT`, which tests shorten.
    playing_state_timeout: Duration,
    output_mix: Arc<OutputMix>,
    /// The channels of the output stream when the mix last followed it.
    mix_channels: u32,
    /// Shared with the output's `ReplayGain` probe, which applies the gain of
    /// each stream; see `gain_stage`.
    gain_stage: Arc<GainStage>,
    /// Tracks that failed since a track last played to its end or a
    /// command started or navigated playback.
    consecutive_failures: u32,
    /// The first missing plugin reported in the current pipeline run.
    missing_plugin: Option<MissingPlugin>,
    /// The first current track found missing since failures were last
    /// forgotten. Its old path may have been given to the pipeline after
    /// a rename that has not reached the engine yet.
    missing_on_open: Option<MissingTrack>,
    /// The file whose stream a `parsebin` held after exposing it since
    /// failures were last forgotten. The run was started again for it; see
    /// `handle_stalled_stream`.
    stalled_file: Option<PathBuf>,
    /// Shared with the about-to-finish callback and the probes on the
    /// outputs of the pipeline's sources; see `InputSwitches`.
    input_switches: Arc<InputSwitches>,
    /// Shared with the about-to-finish callback, which activates the
    /// successor's source in it; see `SourceActivation`.
    source_activation: Arc<SourceActivation>,
    /// Shared with the pipeline's file sources, which leave their files to
    /// their readers to close when they stop; see `file_source`.
    releases: Arc<Releases>,
    /// How long such a file may stay open before the user is told:
    /// `RELEASE_REPORT_AFTER`, which tests shorten.
    release_report_after: Duration,
    /// The messages the engine loop's bus handler has seen and those the
    /// engine took; `None` without the loop.
    bus_count: Option<BusCount>,
    #[cfg(test)]
    about_to_finish: Arc<AboutToFinishCalls>,
    /// How often the engine loop has woken.
    #[cfg(test)]
    wakes: Arc<AtomicU64>,
}

/// How long the file of a file source that stopped may stay open, behind a
/// read in progress or in its close, before the engine tells the user that
/// the file cannot be released.
///
/// The read or close waits for a drive or a network share that does not
/// answer, and playback has gone on without it, so this decides only when
/// to report it. A sleeping hard disk spins up within about 10 s, and the
/// kernel's SCSI layer times a command out after 30 s, so a file still open
/// after 15 s waits for a drive that did not wake up, or for a share that
/// stopped answering, and the user hears of it before the kernel retries.
const RELEASE_REPORT_AFTER: Duration = Duration::from_secs(15);

/// How long the engine waits, when it stops, for its file sources' readers
/// to close their files, before it reports the files as not released. A
/// read and a close that the storage answers take milliseconds; this only
/// keeps them from counting, within the bounded shutdown of the bridge.
const EXIT_RELEASE_WAIT: Duration = Duration::from_millis(200);

/// How long the engine waits for a message its bus handler has seen to
/// reach the bus's queue. The posting thread queues it right after the
/// handler returns, so this bound only keeps a miscount from stalling the
/// engine for longer.
const BUS_QUEUE_WAIT: gst::ClockTime = gst::ClockTime::from_seconds(1);

/// What the engine loop knows of the messages on its bus. The bus calls its
/// sync handler, which wakes the loop, before it queues the message, so the
/// loop can wake to an empty bus while the message is on its way into the
/// queue. With nothing else to wake it, a paused or stopped engine would
/// sleep with the message queued, so it waits for every message counted.
struct BusCount {
    /// The messages the sync handler has seen.
    posted: Arc<AtomicU64>,
    /// The messages the engine took off the bus.
    taken: u64,
}

pub fn spawn_engine(
    analysis_tx: Sender<AnalysisCommand>,
    event_tx: Sender<PlaybackEvent>,
    failure: &Arc<OnceLock<String>>,
    exit_tx: Sender<EngineExit>,
) -> Sender<PlaybackCommand> {
    spawn_engine_with_output(analysis_tx, event_tx, failure, exit_tx, build_output_sink)
}

/// Spawn the engine with a fake sink, which keeps the playback clock, as
/// its output, for tests outside this module.
#[cfg(test)]
pub fn spawn_engine_on_test_output(
    analysis_tx: Sender<AnalysisCommand>,
    event_tx: Sender<PlaybackEvent>,
    failure: &Arc<OnceLock<String>>,
    exit_tx: Sender<EngineExit>,
) -> Sender<PlaybackCommand> {
    spawn_engine_with_output(analysis_tx, event_tx, failure, exit_tx, || {
        Ok((
            gst::ElementFactory::make("fakesink")
                .property("sync", true)
                .build()?,
            None,
        ))
    })
}

/// Wait until `GStreamer` has loaded its plugin registry, before a test
/// starts an engine.
///
/// With an empty cache directory, as in a new CI job, the first
/// initialization rebuilds the registry, which takes about a second, and
/// longer on a busy machine. The engine initializes `GStreamer` as it
/// starts, and confirms that it stopped only once it has started, so a test
/// that stops an engine soon after starting it, as the bridge's shutdown
/// tests do, would wait for the rebuild within the bridge's playback
/// shutdown timeout. Initialization happens once per process, and callers
/// wait while it runs, so the tests wait for one rebuild here instead.
#[cfg(test)]
fn wait_for_gstreamer_registry() {
    // The engine reports a failure when it starts.
    let _ = gst::init();
}

/// Spawn the engine with the audio output that `build_output` creates
/// after `GStreamer` is initialized. When the engine cannot start, the
/// thread records why in `failure`, reports it, and exits, so that later
/// commands fail. When the engine stops, it sends what it left behind to
/// `exit_tx`.
fn spawn_engine_with_output(
    analysis_tx: Sender<AnalysisCommand>,
    event_tx: Sender<PlaybackEvent>,
    failure: &Arc<OnceLock<String>>,
    exit_tx: Sender<EngineExit>,
    build_output: fn() -> anyhow::Result<Output>,
) -> Sender<PlaybackCommand> {
    #[cfg(test)]
    wait_for_gstreamer_registry();
    let (cmd_tx, cmd_rx) = unbounded::<PlaybackCommand>();
    let failure = Arc::clone(failure);

    let spawned = std::thread::Builder::new()
        .name("ferrous-playback-gst".to_string())
        .spawn(move || {
            match start_gst_engine(event_tx.clone(), analysis_tx, build_output) {
                Ok((runtime, bus)) => {
                    let _ = exit_tx.send(run_gst_engine(runtime, &bus, &cmd_rx));
                }
                Err(err) => {
                    // Commands fail from now on, before the failure is
                    // reported.
                    drop(cmd_rx);
                    let detail = format!("{err:#}");
                    eprintln!("[ferrous] gstreamer playback engine failed: {detail}");
                    let _ = failure.set(detail.clone());
                    let _ = event_tx.send(PlaybackEvent::Error(PlaybackError {
                        path: None,
                        detail,
                        outcome: PlaybackErrorOutcome::EngineUnavailable,
                    }));
                }
            }
        });
    if let Err(err) = spawned {
        // The command receiver was dropped with the closure, so commands
        // report the engine as unavailable.
        eprintln!("[ferrous] failed to start the playback thread: {err}");
    }

    cmd_tx
}

impl GstPlaybackRuntime {
    /// How long the engine waits for a command, a bus message, or a seek
    /// location before it has timed work to do at `now`: a volume fade,
    /// the cadence of playback, a run that has not reached its state in
    /// time, or a file whose release is due to be reported. `None` while
    /// nothing is due; paused or stopped, the engine then sleeps until
    /// something wakes it.
    fn command_wait_timeout(&self, now: Instant) -> Option<Duration> {
        if self.volume_ramp_pending() {
            Some(VOLUME_RAMP_TICK)
        } else if self.snapshot.state == PlaybackState::Playing || self.buffering_active {
            Some(Duration::from_millis(20))
        } else {
            [
                self.stuck_state_change_due(),
                self.releases.next_due(self.release_report_after),
            ]
            .into_iter()
            .flatten()
            .min()
            .map(|due| due.saturating_duration_since(now))
        }
    }

    fn new(
        playbin: gst::Element,
        queue_state: Arc<Mutex<GaplessQueue>>,
        analysis_tx: Sender<AnalysisCommand>,

        event_tx: Sender<PlaybackEvent>,
        output_mix: Arc<OutputMix>,
        stream_durations: Arc<Mutex<StreamDurations>>,
        stream_ends: Arc<Mutex<StreamEndHold>>,
    ) -> Self {
        // The runtime changes the pipeline's state only in
        // `set_pipeline_state`, which orders it against the type finding.
        let source_activation = SourceActivation::connect(&playbin);
        let releases = Arc::new(Releases::default());
        let (located_tx, located_rx) = unbounded();
        let flac_parsers = track_flac_parsers(&playbin);
        releases.track(&playbin);
        let (stream_volume, stream_volume_rx) = StreamVolumeWatch::new(1.0);
        Self {
            playbin,
            scrub: None,
            scrub_sink: String::from("fakesink"),
            monitor: None,
            output_sink: None,
            routing: Routing::default(),
            queue_state,
            analysis_tx,

            track_token_counter: 0,
            marker_play_counter: 0,
            event_tx,
            snapshot: PlaybackSnapshot {
                volume: 1.0,
                ..PlaybackSnapshot::default()
            },
            target_volume: 1.0,
            applied_volume: 1.0,
            output_rise: OutputRise::Steady,
            startup_ramp_hold_left: None,
            volume_ramp_tick_at: None,
            stream_volume,
            stream_volume_rx,
            stream_muted: false,
            volume_commands: 0,
            buffering_active: false,
            seek_requests: 0,
            queued_seek: None,
            seek_in_flight: None,
            locator: SeekLocator::new(located_tx),
            locate_generation: 0,
            locating: None,
            located: None,
            located_rx,
            flac_parsers,
            restart: None,
            stream_ends,
            last_seek_issued_at: None,
            last_seek_released_at: None,
            last_seek_target: None,
            clock: clock::system_clock(),
            output_segments: Arc::default(),
            awaiting_run_stream_start: true,
            last_stream_group: None,
            stream_durations,
            playing_state_requested_at: None,
            playing_state_timeout: Self::PLAYING_STATE_TIMEOUT,
            output_mix,
            mix_channels: 0,
            gain_stage: GainStage::new(),
            consecutive_failures: 0,
            missing_plugin: None,
            missing_on_open: None,
            stalled_file: None,
            input_switches: Arc::default(),
            source_activation,
            releases,
            release_report_after: RELEASE_REPORT_AFTER,
            bus_count: None,
            #[cfg(test)]
            about_to_finish: Arc::default(),
            #[cfg(test)]
            wakes: Arc::default(),
        }
    }

    fn emit_snapshot(&self) {
        let mut snapshot = self.snapshot.clone();
        if let Some(session) = &self.scrub {
            let at = *session.progress.lock();
            snapshot.position = at.position;
            snapshot.scrub_travel = at.travel;
            snapshot.scrub_id = session.id;
            snapshot.position_advancing = false;
            snapshot.scrub_rate = at.rate;
            snapshot.position_sampled_at = at.sampled_at;
        }
        let _ = self.event_tx.send(PlaybackEvent::Snapshot(snapshot));
    }

    fn scrub_controls(&self, rate: f64) -> scrub::Controls {
        scrub::Controls {
            rate,
            volume: if self.stream_muted {
                0.0
            } else {
                self.snapshot.volume
            },
            // The stage has an applied gain whenever ReplayGain is enabled,
            // but only the report identifies it as this track's. Wait for
            // that report on a cold cue instead of starting at unity.
            gain: self
                .snapshot
                .replay_gain
                .map(|report| report.applied.linear)
                .or_else(|| self.gain_stage.output().applied.is_none().then_some(1.0)),
            mix: self.output_mix.load(),
            levels: Arc::clone(&self.snapshot.channel_levels),
            pans: Arc::clone(&self.snapshot.channel_pans),
            // The scrub decoder may supply a fallback mask. A confirmed
            // independent stereo mix must keep the playback routing.
            layout: self.snapshot.mogg_layout().or_else(|| {
                (self.snapshot.pan_channels() > 0).then_some(super::MoggChannelMode::Independent)
            }),
        }
    }

    fn scrub_command(&mut self, command: ScrubCommand) {
        match command {
            ScrubCommand::Begin {
                id,
                track_token,
                origin,
                rate,
            } => {
                if track_token != self.snapshot.track_token || id == 0 || !rate.is_finite() {
                    return;
                }
                let Some(path) = self.snapshot.current.clone() else {
                    return;
                };
                self.finish_scrub(false);
                let origin = if self.snapshot.duration.is_zero() {
                    origin
                } else {
                    origin.min(self.snapshot.duration)
                };
                if self.snapshot.state == PlaybackState::Stopped {
                    let Some(stamp) = self.snapshot.recording_stamp() else {
                        self.report_failure(
                            Some(path),
                            "file unavailable".into(),
                            PlaybackErrorOutcome::ScrubFailed,
                        );
                        return;
                    };
                    self.cue(origin, stamp);
                } else {
                    self.pause();
                }
                if self.snapshot.state != PlaybackState::Paused {
                    return;
                }
                let source = scrub::Source {
                    audio_track: self.snapshot.audio_track,
                    path: path.clone(),
                    recording: self.snapshot.recording.clone(),
                    duration: self.snapshot.duration,
                    sink: self.scrub_sink.clone(),
                    device: self.routing.target.clone(),
                };
                let initial = scrub::Progress {
                    position: origin,
                    travel: self.snapshot.scrub_travel,
                    sampled_at: (self.clock)(),
                    rate: 0.0,
                };
                match scrub::Session::start(
                    id,
                    source,
                    initial,
                    self.scrub_controls(rate.clamp(-1.0, 1.0)),
                ) {
                    Ok(session) => {
                        // This position supersedes even a seek still waiting
                        // for the locator or pipeline. It did not land.
                        self.snapshot.seek_serial = self.seek_requests;
                        self.snapshot.replace_marker(None);
                        self.scrub = Some(session);
                        self.emit_snapshot();
                    }
                    Err(error) => self.report_failure(
                        Some(path),
                        error.to_string(),
                        PlaybackErrorOutcome::ScrubFailed,
                    ),
                }
            }
            ScrubCommand::Rate { id, rate } => {
                if let Some(session) = self
                    .scrub
                    .as_ref()
                    .filter(|s| s.id == id && rate.is_finite())
                {
                    session.controls.lock().rate = rate.clamp(-1.0, 1.0);
                }
            }
            ScrubCommand::End { id } => {
                if self.scrub.as_ref().is_some_and(|s| s.id == id) {
                    self.finish_scrub(true);
                }
            }
        }
    }

    fn finish_scrub(&mut self, released: bool) {
        let Some(session) = self.scrub.take() else {
            return;
        };
        let at = *session.progress.lock();
        drop(session);
        self.snapshot.scrub_travel = at.travel;
        if released {
            self.snapshot.replace_marker(Some(at.position));
        }
        self.park_at(at.position);
    }

    fn park_at(&mut self, position: Duration) {
        self.set_position_sample(position, false);
        // Play must wait for the cue, including a FLAC frame lookup
        // before the pipeline can even take the seek.
        self.restart.get_or_insert(RunRestart::Seeking);
        self.queue_seek(SeekTarget {
            position,
            serial: 0,
            cue: true,
        });
        self.emit_snapshot();
    }

    fn scrub_updated(&mut self) {
        let Some(session) = &self.scrub else { return };
        let failure = match session.failure.try_recv() {
            Ok(detail) => Some(detail),
            Err(crossbeam_channel::TryRecvError::Disconnected) => {
                Some("scrub worker stopped".into())
            }
            Err(crossbeam_channel::TryRecvError::Empty) => None,
        };
        if let Some(detail) = failure {
            self.finish_scrub(false);
            self.report_failure(
                self.snapshot.current.clone(),
                detail,
                PlaybackErrorOutcome::ScrubFailed,
            );
            return;
        }
        self.follow_replay_gain();
        self.emit_snapshot();
    }

    fn clear_recent_seek_trace(&mut self) {
        self.last_seek_issued_at = None;
        self.last_seek_released_at = None;
        self.last_seek_target = None;
    }

    /// Whether a seek waits for the pipeline. Positions are not sampled
    /// meanwhile: until the seek lands they describe neither the old nor
    /// the new position.
    fn seek_pending(&self) -> bool {
        self.queued_seek.is_some() || self.seek_in_flight.is_some()
    }

    /// Whether the pipeline runs a restart that waits for its seek before
    /// it may play.
    fn restarting(&self) -> bool {
        matches!(
            self.restart,
            Some(RunRestart::Prerolling | RunRestart::Seeking)
        )
    }

    /// Whether the pipeline position advances in real time: playback plays,
    /// the pipeline has reached Playing and is not leaving it, and no seek,
    /// restart, or buffering holds it.
    fn pipeline_advancing(&self) -> bool {
        self.snapshot.state == PlaybackState::Playing
            && !self.seek_pending()
            && !self.restarting()
            && !self.buffering_active
            && self.playbin.current_state() == gst::State::Playing
            && self.playbin.pending_state() == gst::State::VoidPending
    }

    /// Report that the pipeline is at `position` now, and whether it
    /// advances from there. A position that stands still keeps its time
    /// stamp. Returns whether the snapshot changed.
    fn set_position_sample(&mut self, position: Duration, advancing: bool) -> bool {
        let now = (self.clock)();
        self.set_position_sample_at(position, now, advancing)
    }

    /// [`Self::set_position_sample`] for a position read at `sampled_at`.
    fn set_position_sample_at(
        &mut self,
        position: Duration,
        sampled_at: MonotonicTime,
        advancing: bool,
    ) -> bool {
        if !advancing && !self.snapshot.position_advancing && self.snapshot.position == position {
            return false;
        }
        // A stream that has not started keeps the time it starts at: the
        // pipeline reports its start until then.
        if advancing
            && self.snapshot.position_advancing
            && position.is_zero()
            && self.snapshot.position.is_zero()
            && sampled_at < self.snapshot.position_sampled_at
        {
            return false;
        }
        self.snapshot.position = position;
        self.snapshot.position_sampled_at = sampled_at;
        self.snapshot.position_advancing = advancing;
        true
    }

    /// Read the pipeline position into the snapshot. A pipeline that cannot
    /// tell where it is keeps the last position, which no longer advances.
    /// Returns whether the snapshot changed.
    fn sample_pipeline_position(&mut self) -> bool {
        let Some((position, current_stream)) = self.query_pipeline_position() else {
            return self.set_position_sample(self.snapshot.position, false);
        };
        let now = (self.clock)();
        let advancing = self.pipeline_advancing();
        self.apply_position_read(position, now, advancing, current_stream)
    }

    /// The pipeline position, and whether the output answered it from the
    /// segment of the current track's stream.
    fn query_pipeline_position(&self) -> Option<(Duration, bool)> {
        // The output never goes back to a stream it has left, so a query
        // between two checks that both find the current stream's segment
        // answers from it.
        let applied_before = self.output_applies_current_stream();
        let position = self.playbin.query_position::<gst::ClockTime>()?;
        let current_stream = applied_before && self.output_applies_current_stream();
        Some((Duration::from_nanos(position.nseconds()), current_stream))
    }

    /// Where the current track is now: the pipeline position, unless the
    /// output answers it from another stream's segment, or the pipeline
    /// cannot tell; then where the snapshot's sample has reached.
    fn current_track_position(&self) -> Duration {
        match self.query_pipeline_position() {
            Some((position, true)) => position,
            Some((_, false)) => self.sampled_position_at((self.clock)()),
            None => self.snapshot.position,
        }
    }

    /// Whether the output applies the segment of the stream that the
    /// engine saw start last, so that a position query answers on the
    /// timeline of the current track; see `OutputSegments`. A stream
    /// without a group cannot be told apart, and its position is taken as
    /// the pipeline reports it.
    fn output_applies_current_stream(&self) -> bool {
        let Some(current) = self.last_stream_group else {
            return true;
        };
        match self.output_segments.applied() {
            OutputSegment::Of(Some(applied)) => applied == current,
            OutputSegment::Of(None) => true,
            OutputSegment::Changing => false,
        }
    }

    /// Report a pipeline position read at `now`, while the pipeline
    /// `advancing` or not, which the output answered from the segment of
    /// the current track's stream if `current_stream`. Returns whether the
    /// snapshot changed.
    ///
    /// A reading from another stream's segment is not the current track's
    /// position: right after a gapless switch, it is on the previous
    /// track's timeline, and right before the engine sees the successor
    /// start, on the successor's. The current sample stands for it then,
    /// which is what the UI shows: while the position advances, the sample
    /// holds; otherwise the position stops where that sample has reached.
    /// Whether the position advances is always taken from the pipeline.
    fn apply_position_read(
        &mut self,
        position: Duration,
        now: MonotonicTime,
        advancing: bool,
        current_stream: bool,
    ) -> bool {
        if current_stream {
            return self.set_position_sample_at(position, now, advancing);
        }
        if advancing && self.snapshot.position_advancing {
            return false;
        }
        let reached = self.sampled_position_at(now);
        self.set_position_sample_at(reached, now, advancing)
    }

    /// Where the snapshot's position sample has reached at `now`.
    fn sampled_position_at(&self, now: MonotonicTime) -> Duration {
        let mut position = self.snapshot.position;
        if self.snapshot.position_advancing {
            position += now.saturating_duration_since(self.snapshot.position_sampled_at);
        }
        if self.snapshot.duration.is_zero() {
            position
        } else {
            position.min(self.snapshot.duration)
        }
    }

    #[cfg(feature = "profiling-logs")]
    fn recent_seek_trace(&self) -> RecentSeekTrace {
        recent_seek_trace(
            self.last_seek_target,
            self.last_seek_issued_at.map(|issued| issued.elapsed()),
            self.last_seek_released_at
                .map(|released| released.elapsed()),
        )
    }

    #[cfg(feature = "profiling-logs")]
    fn clock_trace(&self) -> GstClockTrace {
        gst_clock_trace(
            self.playbin.current_state(),
            self.playbin.pending_state(),
            self.playbin.current_running_time(),
            self.playbin.current_clock_time(),
            self.playbin.base_time(),
        )
    }

    #[cfg(feature = "profiling-logs")]
    fn log_seek_event(
        &self,
        requested: Duration,
        target: Duration,
        cancelled_gapless_advance: bool,
        seek_result_ok: bool,
    ) {
        let clock_trace = self.clock_trace();
        eprintln!(
            "[gst-seek] requested_ms={} target_ms={} result={} cancelled_gapless={} current_state={:?} pending_state={:?} running_time_ms={} clock_time_ms={} base_time_ms={} current={}",
            duration_ms_i128(requested),
            duration_ms_i128(target),
            if seek_result_ok { "ok" } else { "err" },
            i32::from(cancelled_gapless_advance),
            clock_trace.current_state,
            clock_trace.pending_state,
            clock_trace.running,
            clock_trace.clock,
            clock_trace.base,
            self
                .snapshot
                .current
                .as_ref()
                .map_or_else(|| "<none>".to_string(), |current| current.display().to_string()),
        );
    }

    #[cfg(feature = "profiling-logs")]
    fn log_seek_hold_release(&self, target: Duration) {
        let seek_trace = recent_seek_trace(
            Some(target),
            self.last_seek_issued_at.map(|issued| issued.elapsed()),
            Some(Duration::ZERO),
        );
        let clock_trace = self.clock_trace();
        eprintln!(
            "[gst-seek-hold] phase=clear target_ms={} since_seek_ms={} since_seek_release_ms={} current_state={:?} pending_state={:?} running_time_ms={} clock_time_ms={} base_time_ms={} current={}",
            seek_trace.target,
            seek_trace.since_issue,
            seek_trace.since_release,
            clock_trace.current_state,
            clock_trace.pending_state,
            clock_trace.running,
            clock_trace.clock,
            clock_trace.base,
            self
                .snapshot
                .current
                .as_ref()
                .map_or_else(|| "<none>".to_string(), |path| path.display().to_string()),
        );
    }

    #[cfg(feature = "profiling-logs")]
    fn log_position_sample(&self, trace: GstPositionTrace) {
        if !heartbeat_trace_enabled() {
            return;
        }
        let seek_trace = self.recent_seek_trace();
        let clock_trace = self.clock_trace();
        eprintln!(
            "[gst-pos] prev_ms={} next_ms={} delta_ms={} jumped_backward={} advancing={} sampled_at_ns={} seek_target_ms={} since_seek_ms={} since_seek_release_ms={} current_state={:?} pending_state={:?} running_time_ms={} clock_time_ms={} base_time_ms={} successor_handed={} current={}",
            trace.previous,
            trace.current,
            trace.delta,
            i32::from(trace.jumped_backward),
            i32::from(self.snapshot.position_advancing),
            self.snapshot.position_sampled_at.as_nanos(),
            seek_trace.target,
            seek_trace.since_issue,
            seek_trace.since_release,
            clock_trace.current_state,
            clock_trace.pending_state,
            clock_trace.running,
            clock_trace.clock,
            clock_trace.base,
            i32::from(
                self.queue_state
                    .lock()
                    .is_ok_and(|queue| queue.successor_handed_to_pipeline())
            ),
            self
                .snapshot
                .current
                .as_ref()
                .map_or_else(|| "<none>".to_string(), |path| path.display().to_string()),
        );
    }

    #[cfg(feature = "profiling-logs")]
    fn log_playbin_state_change(&self, old: gst::State, current: gst::State, pending: gst::State) {
        let seek_trace = self.recent_seek_trace();
        eprintln!(
            "[ferrous] playbin state: {:?} → {:?} (pending {:?}) seek_target_ms={} since_seek_ms={} since_seek_release_ms={}",
            old,
            current,
            pending,
            seek_trace.target,
            seek_trace.since_issue,
            seek_trace.since_release,
        );
    }

    /// Advance identity for every track change.
    fn advance_track_token(&mut self) -> u64 {
        self.scrub = None;
        self.snapshot.scrub_travel = Duration::ZERO;
        self.track_token_counter += 1;
        self.track_token_counter
    }

    /// Report a track change with the snapshot it leaves, as one event.
    fn emit_track_changed(
        &mut self,
        path: PathBuf,
        queue_index: usize,
        kind: TrackChangeKind,
        track_token: u64,
    ) {
        // Publish the new routing with the track, even when a gapless
        // successor needs no new caps event.
        self.snapshot.stereo_mix = self.gain_stage.stereo_mix(&self.snapshot);
        self.follow_replay_gain();
        let _ = self.event_tx.send(PlaybackEvent::TrackChanged {
            path,
            queue_index,
            kind,
            track_token,
            snapshot: self.snapshot.clone(),
        });
    }

    /// Bring the snapshot's queue settings and marks up to the queue's.
    /// Takes the queue lock, so the caller must not hold it.
    fn set_queue_flags(&mut self, repeat_mode: RepeatMode, shuffle_enabled: bool) {
        self.snapshot.repeat_mode = repeat_mode;
        self.snapshot.shuffle_enabled = shuffle_enabled;
        self.refresh_play_next();
    }

    /// Take the queue's rows marked to play next into the snapshot. They
    /// change with commands and when a track starts, on this thread.
    /// Takes the queue lock, so the caller must not hold it.
    fn refresh_play_next(&mut self) {
        if let Ok(queue) = self.queue_state.lock() {
            self.snapshot.play_next = queue.play_next();
        }
    }

    fn reset_channel_mute_state(&mut self) {
        self.output_mix.store(ChannelMix::default());
        self.follow_output_mix();
    }

    /// Bring the snapshot up to what the output plays now. Returns whether
    /// that changed it. The output applies the mix to each stream on its
    /// own, as this learns of a new stream only when it polls.
    fn follow_output_mix(&mut self) -> bool {
        let channels = self.output_mix.channels.load(Ordering::Relaxed);
        let mut mix = self.output_mix.load();
        if channels < self.mix_channels {
            mix.fit_narrower_stream(channels);
            self.output_mix.store(mix);
        }
        self.mix_channels = channels;
        let (muted, soloed) = (mix.muted_in(channels), mix.soloed_in(channels));
        let stereo_mix = self.gain_stage.stereo_mix(&self.snapshot);
        let changed = self.snapshot.stereo_mix != stereo_mix
            || self.snapshot.muted_channels_mask != muted
            || self.snapshot.soloed_channels_mask != soloed;
        self.snapshot.stereo_mix = stereo_mix;
        self.snapshot.muted_channels_mask = muted;
        self.snapshot.soloed_channels_mask = soloed;
        changed
    }

    /// Bring the snapshot's `ReplayGain` up to what the output applies to the
    /// current track. Returns whether that changed it.
    ///
    /// The output starts a stream before the pipeline tells the engine of
    /// it, so it can apply the next track's gain while the engine still
    /// plays the previous one: what it applies counts only once the
    /// stream it applies it to is the current track's, and the gain of the
    /// previous track is kept until then, but not past a track change.
    fn follow_replay_gain(&mut self) -> bool {
        let output = self.gain_stage.output();
        let track_token = self.snapshot.track_token;
        let report = if self.snapshot.state == PlaybackState::Stopped {
            None
        } else if output.playing
            && output.group == self.last_stream_group
            && !self.awaiting_run_stream_start
        {
            output.applied.map(|applied| ReplayGainReport {
                applied,
                track_token,
            })
        } else {
            self.snapshot
                .replay_gain
                .filter(|report| report.track_token == track_token)
        };
        let changed = self.snapshot.replay_gain != report;
        self.snapshot.replay_gain = report;
        changed
    }

    fn set_replay_gain(&mut self, settings: super::ReplayGainSettings) {
        self.gain_stage.set_settings(settings);
        if self.follow_replay_gain() {
            self.emit_snapshot();
        }
    }

    fn switch_to_path(
        &mut self,
        path: PathBuf,
        queue_index: usize,
        kind: TrackChangeKind,
        force_play: bool,
    ) {
        // The track's row left the marks when the queue went to it.
        self.refresh_play_next();
        let Some(uri) = file_uri(&path) else {
            return;
        };
        let track_token = self.advance_track_token();
        if matches!(kind, TrackChangeKind::Manual) {
            self.reset_channel_mute_state();
        }
        self.snapshot.enter_source(queue_index, &kind);
        self.snapshot.audio_track = self.queue_state.lock().map_or(0, |q| q.audio_track());
        self.snapshot.current_queue_index = Some(queue_index);
        self.snapshot.track_token = track_token;
        self.switch_track(path.as_path(), &uri, force_play);
        self.buffering_active = false;
        self.emit_track_changed(path, queue_index, kind, track_token);
    }

    fn stop_with_empty_queue(&mut self) {
        self.mute();
        let _ = self.set_pipeline_state(gst::State::Ready);
        self.begin_pipeline_run(false);
        self.end_startup_fade();
        self.startup_ramp_hold_left = None;
        self.buffering_active = false;
        self.reset_channel_mute_state();
        self.snapshot.audio_track = 0;
        self.snapshot.current = None;
        self.snapshot.current_file = None;
        self.snapshot.recording = None;
        self.snapshot.current_queue_index = None;
        self.snapshot.current_bitrate_kbps = None;
        self.snapshot.track_token = 0;
        self.snapshot.channel_levels = Arc::default();
        self.snapshot.channel_pans = Arc::default();
        self.snapshot.stereo_mix = super::StereoMix::None;
        self.snapshot.mogg_mode = super::MoggChannelMode::default();
        self.snapshot.state = PlaybackState::Stopped;
        self.set_position_sample(Duration::ZERO, false);
        self.snapshot.duration = Duration::ZERO;
    }

    /// Replace the queue with `paths` and open row `current`, or the first
    /// row when `current` is past the last, playing it when `play` is set
    /// and otherwise keeping the playback state.
    fn load_queue(&mut self, paths: Vec<PathBuf>, current: usize, play: bool) {
        if paths.is_empty() {
            return;
        }
        let Ok(mut state) = self.queue_state.lock() else {
            return;
        };
        let cancelled = state.set_queue_at(paths, current);
        let repeat_mode = state.repeat_mode();
        let shuffle_enabled = state.shuffle_enabled();
        let opened = state.current();
        let current_index = state.current_index().unwrap_or(0);
        drop(state);
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        self.release_staged_spectrogram(cancelled, false);
        let Some(opened) = opened else {
            return;
        };
        self.switch_to_path(opened, current_index, TrackChangeKind::Manual, play);
    }

    /// Append `paths`, marked to play next when `play_next` says so.
    fn add_to_queue(&mut self, paths: Vec<PathBuf>, play_next: bool) {
        let Some((cancelled, repeat_mode, shuffle_enabled)) = (match self.queue_state.lock() {
            Ok(mut state) => Some((
                if play_next {
                    state.add_to_queue_play_next(paths)
                } else {
                    state.add_to_queue(paths)
                },
                state.repeat_mode(),
                state.shuffle_enabled(),
            )),
            Err(_) => None,
        }) else {
            return;
        };
        // Also takes the marks into the snapshot.
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        self.continue_after_cancelled_advance(cancelled);
    }

    fn remove_at(&mut self, idx: usize) {
        self.remove_many(&[idx]);
    }

    fn remove_many(&mut self, indices: &[usize]) {
        let Some((removal, next_current, repeat_mode, shuffle_enabled, current_index)) =
            (match self.queue_state.lock() {
                Ok(mut state) => {
                    let removal = state.remove_many(indices);
                    Some((
                        removal,
                        state.current(),
                        state.repeat_mode(),
                        state.shuffle_enabled(),
                        state.current_index(),
                    ))
                }
                Err(_) => None,
            })
        else {
            return;
        };
        self.snapshot.current_queue_index = current_index;
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        match next_current {
            Some(path) if removal.current_removed => {
                self.release_staged_spectrogram(removal.cancelled, false);
                self.switch_to_path(
                    path,
                    current_index.unwrap_or(0),
                    TrackChangeKind::Manual,
                    false,
                );
                return;
            }
            Some(_) => self.continue_after_cancelled_advance(removal.cancelled),
            None => {
                self.release_staged_spectrogram(removal.cancelled, false);
                self.stop_with_empty_queue();
            }
        }
        self.emit_snapshot();
    }

    fn move_queue_item(&mut self, from: usize, to: usize) {
        let Some((cancelled, repeat_mode, shuffle_enabled, current_index)) =
            (match self.queue_state.lock() {
                Ok(mut state) => Some((
                    state.move_item(from, to),
                    state.repeat_mode(),
                    state.shuffle_enabled(),
                    state.current_index(),
                )),
                Err(_) => None,
            })
        else {
            return;
        };
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        self.snapshot.current_queue_index = current_index;
        self.continue_after_cancelled_advance(cancelled);
    }

    /// See [`PlaybackCommand::ReorderQueue`].
    fn reorder_queue(&mut self, order: &[usize]) {
        self.edit_queue_rows(|state| state.reorder(order));
    }

    /// See [`PlaybackCommand::InsertIntoQueue`].
    fn insert_into_queue(&mut self, at: usize, paths: Vec<PathBuf>) {
        self.edit_queue_rows(|state| state.insert(at, paths));
    }

    /// Apply `edit`, which moves rows but keeps the committed track open,
    /// and follow the committed track's row.
    fn edit_queue_rows(
        &mut self,
        edit: impl FnOnce(&mut GaplessQueue) -> Option<CancelledAdvance>,
    ) {
        let Some((cancelled, repeat_mode, shuffle_enabled, current_index)) =
            (match self.queue_state.lock() {
                Ok(mut state) => Some((
                    edit(&mut state),
                    state.repeat_mode(),
                    state.shuffle_enabled(),
                    state.current_index(),
                )),
                Err(_) => None,
            })
        else {
            return;
        };
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        self.snapshot.current_queue_index = current_index;
        self.continue_after_cancelled_advance(cancelled);
    }

    /// Change the rows marked to play next with `edit`. A staged successor
    /// that would no longer play next, or would play next by another pick,
    /// is dropped, and the current track plays on without it; one that is
    /// still the same file by the same pick stays staged.
    fn edit_play_next(&mut self, edit: impl FnOnce(&mut GaplessQueue) -> Option<CancelledAdvance>) {
        // The rows stay, and so does the row the snapshot has: a stopped
        // track has none.
        let Some(cancelled) = self
            .queue_state
            .lock()
            .ok()
            .map(|mut state| edit(&mut state))
        else {
            return;
        };
        self.refresh_play_next();
        self.continue_after_cancelled_advance(cancelled);
    }

    /// See [`PlaybackCommand::RestoreQueue`].
    fn restore_queue(&mut self, paths: Vec<PathBuf>, current: usize, marks: &PlayNextRestore) {
        let Some(last) = paths.len().checked_sub(1) else {
            return;
        };
        let current = current.min(last);
        let Ok(mut state) = self.queue_state.lock() else {
            return;
        };
        let open_row = self
            .snapshot
            .current
            .as_ref()
            .and_then(|open| state.restored_row(&paths, current, marks, open));
        let Some(row) = open_row else {
            let marked = play_next::restored(&state.play_next(), marks, paths.len());
            let cancelled = state.set_queue(paths);
            let target = state.set_current(current);
            // After the current row is set, which would unmark it.
            let _ = state.set_play_next(marked);
            let (repeat_mode, shuffle_enabled) = (state.repeat_mode(), state.shuffle_enabled());
            drop(state);
            self.set_queue_flags(repeat_mode, shuffle_enabled);
            self.release_staged_spectrogram(cancelled, false);
            if self.snapshot.state != PlaybackState::Stopped {
                self.stop();
            }
            if let Some(target) = target {
                self.switch_to_path(target.path, target.index, TrackChangeKind::Manual, false);
            }
            return;
        };
        let cancelled = state.restore(paths, row, marks);
        let (repeat_mode, shuffle_enabled) = (state.repeat_mode(), state.shuffle_enabled());
        drop(state);
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        // A stopped track has no row until it plays again; see `enter_stopped`.
        if self.snapshot.state != PlaybackState::Stopped {
            self.snapshot.current_queue_index = Some(row);
        }
        self.continue_after_cancelled_advance(cancelled);
        self.emit_snapshot();
    }

    fn clear_queue(&mut self) {
        let flags = if let Ok(mut state) = self.queue_state.lock() {
            Some((state.clear(), state.repeat_mode(), state.shuffle_enabled()))
        } else {
            None
        };
        if let Some((cancelled, repeat_mode, shuffle_enabled)) = flags {
            self.set_queue_flags(repeat_mode, shuffle_enabled);
            self.release_staged_spectrogram(cancelled, false);
        }
        self.stop_with_empty_queue();
        self.emit_snapshot();
    }

    /// Make row `idx` the current track, playing it when `play` is set and
    /// otherwise keeping the playback state.
    fn play_at(&mut self, idx: usize, play: bool) {
        let Ok(mut state) = self.queue_state.lock() else {
            return;
        };
        let repeat_mode = state.repeat_mode();
        let shuffle_enabled = state.shuffle_enabled();
        let target = state.set_current(idx);
        drop(state);
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        let Some(target) = target else {
            return;
        };
        self.release_staged_spectrogram(target.cancelled, false);
        self.switch_to_path(target.path, target.index, TrackChangeKind::Manual, play);
    }

    /// Play row `idx` from its start as a jump within the shuffle's round;
    /// see [`PlaybackCommand::JumpTo`].
    fn jump_to(&mut self, idx: usize) {
        let Ok(mut state) = self.queue_state.lock() else {
            return;
        };
        let repeat_mode = state.repeat_mode();
        let shuffle_enabled = state.shuffle_enabled();
        let target = state.jump_to(idx);
        drop(state);
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        let Some(target) = target else {
            return;
        };
        self.release_staged_spectrogram(target.cancelled, false);
        self.switch_to_path(target.path, target.index, TrackChangeKind::Manual, true);
    }

    /// Apply a burst of Next (`true`) and Previous presses: move once per
    /// press, and start only the track the moves end on.
    fn navigate(&mut self, moves: &[bool]) {
        let Ok(mut state) = self.queue_state.lock() else {
            return;
        };
        let repeat_mode = state.repeat_mode();
        let shuffle_enabled = state.shuffle_enabled();
        let resume_from_pause = self.snapshot.state == PlaybackState::Paused;
        let mut target: Option<ManualMove> = None;
        for &next in moves {
            let step = if next {
                state.next_manual()
            } else {
                state.previous_manual()
            };
            if let Some(mut step) = step {
                step.cancelled = CancelledAdvance::merge(
                    target.as_ref().and_then(|target| target.cancelled),
                    step.cancelled,
                );
                target = Some(step);
            }
        }
        drop(state);
        self.set_queue_flags(repeat_mode, shuffle_enabled);
        let Some(target) = target else {
            return;
        };
        self.release_staged_spectrogram(target.cancelled, false);
        self.switch_to_path(
            target.path,
            target.index,
            TrackChangeKind::Manual,
            resume_from_pause,
        );
    }

    fn play_from_marker(&mut self) {
        if let Some(position) = self
            .snapshot
            .begin_marker_play(&mut self.marker_play_counter)
        {
            match self.snapshot.state {
                PlaybackState::Stopped => self.preroll_cue(position),
                PlaybackState::Paused => {
                    // A release has already queued the cue. Play can arrive
                    // before it lands, even before the UI sees the pause.
                    let target = self
                        .queued_seek
                        .or(self.seek_in_flight)
                        .map_or(self.snapshot.position, |seek| seek.position);
                    if target != position {
                        // The cue supersedes any pending user seek without
                        // reporting that it landed.
                        self.snapshot.seek_serial = self.seek_requests;
                        self.park_at(position);
                    }
                }
                PlaybackState::Playing => {}
            }
        }
        self.play();
    }

    fn play(&mut self) {
        let was_stopped = self.snapshot.state == PlaybackState::Stopped;
        let mut restart_path = None;
        if let Ok(state) = self.queue_state.lock() {
            self.snapshot.current_queue_index = state.current_index();
            if was_stopped && state.current() == self.snapshot.current {
                restart_path.clone_from(&self.snapshot.current);
            }
        }
        // A stopped pipeline reopens its URI, which is stale if the current
        // file was renamed. A playing stream keeps reading the renamed file,
        // but playbin3 takes a URI set during playback as the next gapless
        // track, so the URI is only replaced once the pipeline has stopped.
        if let Some(path) = restart_path.as_deref() {
            if let Some(uri) = file_uri(path) {
                self.set_run_uri(path, &uri);
            }
        }
        if was_stopped {
            // A stopped pipeline holds no buffer, and the track plays
            // from its start.
            self.begin_track_start();
        }
        self.buffering_active = false;
        if self.restarting() {
            // Play waits for the seek to land. A scrub can park on a
            // paused run that still needs to preroll before taking it.
            self.playing_state_requested_at
                .get_or_insert_with(Instant::now);
            self.snapshot.state = PlaybackState::Playing;
            self.emit_snapshot();
            return;
        }
        let applies_volume = self.output_applies_volume();
        if !was_stopped && self.output_silenced() && applies_volume.is_none() {
            // A new run of a paused player, such as of a track picked while
            // paused, whose output picks its sink only as the run prerolls:
            // autoaudiosink picks it when playsink sets the output up. How
            // the output comes up is decided once the run has prerolled,
            // which it does before it can play anyway; see
            // `handle_async_done`. Play again meanwhile leaves that so. A
            // run that never prerolls is reported like one that never
            // plays.
            self.output_rise = OutputRise::SilencedUntilPreroll;
            self.playing_state_requested_at
                .get_or_insert_with(Instant::now);
            self.snapshot.state = PlaybackState::Playing;
            self.emit_snapshot();
            return;
        }
        // A paused pipeline that plays from its track's start, with the
        // volume applied as the output plays, plays the buffer it holds at
        // the volume, so the track's own attack is heard as recorded.
        // Otherwise the held buffer keeps the gain it was prerolled at, and
        // the output fades from there, below.
        let resumed_at_track_start =
            !was_stopped && self.resumes_at_track_start() && applies_volume == Some(true);
        if resumed_at_track_start {
            self.begin_track_start();
        }
        if self.output_silenced() {
            self.output_rise = OutputRise::Steady;
        }
        // A state change that fails, such as for a file that is missing,
        // posts the error, which skips the track or stops. Until then
        // playback plays, so the track skipped to plays.
        // A pipeline that already plays posts no state change for another
        // request to play, so only a change that follows is timed. A run
        // still on its way to Playing keeps the time it was asked at, so
        // pressing Play again does not hide a run that never plays.
        let already_playing = self.playbin.current_state() == gst::State::Playing
            && self.playbin.pending_state() == gst::State::VoidPending;
        let _ = self.set_pipeline_state(gst::State::Playing);
        if !already_playing {
            self.playing_state_requested_at
                .get_or_insert_with(Instant::now);
        }
        if was_stopped || resumed_at_track_start {
            // Re-assert the volume after the state transition, so that
            // elements the new run created also have it.
            self.write_applied_volume();
        }
        self.snapshot.state = PlaybackState::Playing;
        // The position advances once the pipeline has reached Playing.
        self.sample_pipeline_position();
        if (self.target_volume - self.applied_volume).abs() > f32::EPSILON {
            self.output_rise = OutputRise::StartupFade;
        }
        self.emit_snapshot();
    }

    fn route_output(&mut self, preference: AudioOutput, devices: Arc<[AudioDevice]>) {
        // The UI may have seen a failed target as unavailable. A fresh
        // selection or provider update restores the full list.
        let refresh = devices != self.routing.devices || preference != self.routing.preference;
        let (changed, pause) = self.routing.update(preference, devices);
        if refresh || changed {
            let _ = self
                .event_tx
                .send(PlaybackEvent::AudioDevices(self.routing.devices.clone()));
        }
        if changed {
            self.reopen_output(pause);
        }
    }

    fn reopen_output(&mut self, pause: bool) {
        self.finish_scrub(false);
        if pause {
            self.pause();
        }
        if self.snapshot.state == PlaybackState::Stopped {
            self.apply_output_device();
        } else {
            // Reopen even during preroll. This also lets the server choose
            // the default again: setting a null device on a running stream
            // is not a move to the default device.
            self.restart = Some(RunRestart::Required);
            self.restart_at_current_position();
        }
    }

    fn apply_output_device(&self) {
        if let Some(sink) = &self.output_sink {
            configure_device(sink, self.routing.target.as_deref());
        }
    }

    fn pause(&mut self) {
        if self.snapshot.state != PlaybackState::Playing {
            return;
        }
        self.buffering_active = false;
        if self.output_rise == OutputRise::SilencedUntilPreroll {
            // The run no longer plays once it has prerolled.
            self.output_rise = OutputRise::Silenced;
        }
        // Only a new run started for a seek must still preroll on
        // deadline. Pause cancels the wait for Play after a scrub.
        if self.restart != Some(RunRestart::Prerolling) {
            self.playing_state_requested_at = None;
        }
        if self.restarting() {
            // The restarted run stays in Paused until its seek has landed.
            self.snapshot.state = PlaybackState::Paused;
            self.emit_snapshot();
            return;
        }
        if self.set_pipeline_state(gst::State::Paused).is_ok() {
            self.snapshot.state = PlaybackState::Paused;
            // Where playback paused, rather than where it was last polled.
            self.sample_pipeline_position();
            self.emit_snapshot();
        }
    }

    fn stop(&mut self) {
        self.mute();
        self.playing_state_requested_at = None;
        if self.set_pipeline_state(gst::State::Ready).is_ok() {
            self.reset_channel_mute_state();
            self.enter_stopped();
            self.emit_snapshot();
        }
    }

    /// Account for a pipeline that was stopped in Ready or Null: the current
    /// track stays current, and Play starts it from the beginning.
    fn enter_stopped(&mut self) {
        self.playing_state_requested_at = None;
        self.begin_pipeline_run(false);
        // The pipeline may have been given the successor. Play must
        // start the stopped track again.
        if let Some(path) = self.snapshot.current.as_deref() {
            if let Some(uri) = file_uri(path) {
                self.set_run_uri(path, &uri);
            }
        }
        self.end_startup_fade();
        self.startup_ramp_hold_left = None;
        self.buffering_active = false;
        self.clear_recent_seek_trace();
        self.snapshot.state = PlaybackState::Stopped;
        self.set_position_sample(Duration::ZERO, false);
        self.snapshot.current_queue_index = None;
        self.snapshot.current_bitrate_kbps = None;
        self.snapshot.replay_gain = None;
    }

    /// Handle `requests` Seek commands in a row, of which only the last
    /// one, to `position`, is carried out. A newer seek replaces one that
    /// waits for the pipeline, so a burst of seeks lands only at its last
    /// target.
    fn seek(&mut self, position: Duration, requests: u64) {
        self.seek_requests = self.seek_requests.saturating_add(requests);
        let serial = self.seek_requests;
        if self.snapshot.current.is_none() || self.snapshot.state == PlaybackState::Stopped {
            self.snapshot.seek_serial = serial;
            self.emit_snapshot();
            return;
        }
        let position = if self.snapshot.duration.is_zero() {
            position
        } else {
            position.min(self.snapshot.duration)
        };
        self.snapshot.replace_marker(None);
        self.queue_seek(SeekTarget {
            position,
            serial,
            cue: false,
        });
    }

    /// See [`PlaybackCommand::Cue`]. The stopped track starts a new run
    /// that prerolls in Paused, takes the seek, and stays paused, as a
    /// restarted run does: Play before the seek has landed plays once it
    /// has, and a newer seek replaces it.
    fn cue(&mut self, position: Duration, expected: FileStamp) {
        let Some(path) = self
            .snapshot
            .current
            .clone()
            .filter(|_| self.snapshot.state == PlaybackState::Stopped)
        else {
            return;
        };
        match self.snapshot.recording_stamp() {
            // Gone, or its drive is not connected: tell the user why the
            // track did not resume.
            None => {
                let detail = FileStamp::missing_detail(&path);
                self.report_failure(Some(path), detail, PlaybackErrorOutcome::NotResumed);
                return;
            }
            // Changed since: it plays from its start, which needs no word.
            Some(stamp) if stamp != expected => return,
            Some(_) => {}
        }
        self.preroll_cue(position);
    }

    // A marker belongs to the loaded track. Only a position restored
    // from disk needs the saved file stamp check above.
    fn preroll_cue(&mut self, position: Duration) {
        if let Ok(state) = self.queue_state.lock() {
            self.snapshot.current_queue_index = state.current_index();
        }
        self.snapshot.state = PlaybackState::Paused;
        self.end_startup_fade();
        self.startup_ramp_hold_left = None;
        self.queued_seek = Some(SeekTarget {
            position,
            serial: 0,
            cue: true,
        });
        // Shown at the target until the seek lands.
        self.set_position_sample(position, false);
        self.restart_for_seek();
        self.emit_snapshot();
    }

    /// Queue `seek` for the pipeline, replacing a seek that waits.
    fn queue_seek(&mut self, seek: SeekTarget) {
        self.queued_seek = Some(seek);
        // Positions are not sampled until the seek lands, and the position
        // does not advance meanwhile.
        if self.snapshot.position_advancing {
            let position = self.current_track_position();
            self.set_position_sample(position, false);
            self.emit_snapshot();
        }
        self.issue_queued_seek();
    }

    /// Give the pipeline the queued seek once it can take it: when it has
    /// prerolled, no other seek is in flight, and it has no successor that
    /// the seek would reach. Called again when the pipeline reports
    /// `async-done`.
    fn issue_queued_seek(&mut self) {
        // A run that is restarted need not have prerolled, and a pipeline
        // that a failure stopped never will.
        if self.restart == Some(RunRestart::Required) || self.pipeline_prerolled() {
            self.give_queued_seek();
        }
    }

    /// Give the queued seek to the pipeline, which has prerolled, or
    /// restart the run for it.
    fn give_queued_seek(&mut self) {
        if self.seek_in_flight.is_some() || self.restart == Some(RunRestart::Prerolling) {
            return;
        }
        let Some(seek) = self.queued_seek else {
            return;
        };
        // playbin3 applies a seek to a successor it was given, and it asks
        // for the successor of a stream it has read to the end only once.
        // Until the seek has been applied, successors are held back and so
        // is the end of every stream, so that the pipeline asks for the
        // successor of the current track after the seek.
        self.hold_handoffs();
        self.hold_stream_ends();
        let cancelled = self.cancel_pending_advance(true);
        if self.restart == Some(RunRestart::Required)
            || cancelled.is_some_and(|cancelled| cancelled.handed_to_pipeline)
        {
            self.restart_for_seek();
            return;
        }
        let method = seek_method_for_path(self.snapshot.current.as_deref());
        if method == SeekMethod::Located
            && self
                .located
                .is_none_or(|(target, _)| target != seek.position)
        {
            // Given once the locator has answered. Until then, successors
            // and stream ends stay held, so the track plays on to its end
            // and no further.
            self.locate_frame(seek.position);
            return;
        }
        self.queued_seek = None;
        if let Some((_, Some(frame))) = self.located.take() {
            self.index_located_frame(frame);
        }
        let applied = self
            .playbin
            .seek_simple(method.flags(), clock_time(seek.position))
            .is_ok();
        self.release_handoffs();
        self.release_stream_ends();
        #[cfg(feature = "profiling-logs")]
        self.log_seek_event(seek.position, seek.position, self.restarting(), applied);
        self.last_seek_issued_at = Some(Instant::now());
        self.last_seek_released_at = None;
        self.last_seek_target = Some(seek.position);
        if applied {
            self.seek_in_flight = Some(seek);
        } else {
            self.finish_seek(seek, None);
        }
    }

    /// Ask the locator for the frame of the current FLAC file that a seek
    /// to `target` starts from, unless it is asked already.
    fn locate_frame(&mut self, target: Duration) {
        if self.locating.is_some_and(|(_, located)| located == target) {
            return;
        }
        let Some(path) = self.snapshot.current.clone() else {
            return;
        };
        self.locate_generation += 1;
        self.locating = Some((self.locate_generation, target));
        self.locator.request(&path, self.locate_generation, target);
    }

    /// The locator answered: the queued seek, if the answer is for it, can
    /// be given now.
    fn handle_located(&mut self, located: Located) {
        let Some((generation, target)) = self.locating else {
            return;
        };
        if generation != located.generation {
            return;
        }
        self.locating = None;
        self.located = Some((target, located.frame));
        self.issue_queued_seek();
    }

    /// Add `frame` to the index of the parsers that read its file, so an
    /// accurate seek starts from it rather than from the last frame they
    /// parsed. A file that replaced the one the pipeline reads, as a save
    /// does, has its frames elsewhere. Adding an entry reads nothing.
    fn index_located_frame(&self, frame: LocatedFrame) {
        let parsers: Vec<gst::Element> = {
            let Ok(mut parsers) = self.flac_parsers.lock() else {
                return;
            };
            parsers.retain(|parser| parser.upgrade().is_some());
            parsers
                .iter()
                .filter_map(gst::glib::WeakRef::upgrade)
                .collect()
        };
        for parser in parsers {
            let file = parser
                .static_pad("sink")
                .and_then(|pad| opened_file_upstream(&pad));
            if file != Some(frame.file) {
                continue;
            }
            if let Ok(parser) = parser.downcast::<gst_base::BaseParse>() {
                parser.add_index_entry(
                    frame.offset,
                    gst::ClockTime::from_nseconds(frame.nanos),
                    true,
                    true,
                );
            }
        }
    }

    /// Whether the pipeline has prerolled in this run, so that it takes a
    /// seek, without waiting for it. Its state becomes Paused before it
    /// posts the `async-done` of its preroll, and stays Paused or Playing
    /// while it goes on to Playing or prerolls again after a seek.
    fn pipeline_prerolled(&self) -> bool {
        let (_, current, _) = self.playbin.state(Some(gst::ClockTime::ZERO));
        current >= gst::State::Paused
    }

    /// The pipeline prerolled after a state change or a seek. It may still
    /// be on its way to Playing, which does not keep it from taking a seek.
    fn handle_async_done(&mut self) {
        self.land_async_done();
        if self.output_rise == OutputRise::SilencedUntilPreroll
            && self.snapshot.state == PlaybackState::Playing
            && !self.restarting()
        {
            // Play waited for the run to preroll, which has set up the
            // output; see `play`.
            self.output_rise = OutputRise::Silenced;
            self.play();
        }
    }

    /// Account for the preroll of a run or seek in the seeks it waited for.
    fn land_async_done(&mut self) {
        if self.restart == Some(RunRestart::Prerolling) {
            // The restarted run takes its seek now.
            self.restart = Some(RunRestart::Seeking);
            self.give_queued_seek();
            return;
        }
        let Some(seek) = self.seek_in_flight.take() else {
            // Give the pipeline a seek that waited for it to preroll.
            self.give_queued_seek();
            return;
        };
        if self.queued_seek.is_some() {
            // A newer seek replaces this one before it is reported.
            self.give_queued_seek();
            return;
        }
        let landing = self
            .playbin
            .query_position::<gst::ClockTime>()
            .map(|position| Duration::from_nanos(position.nseconds()));
        self.finish_seek(seek, Some(landing.unwrap_or(seek.position)));
    }

    /// Account for `seek`, which landed at `landing`, or failed with
    /// `None`. A seek of the user is reported, and a restarted run plays
    /// again if playback is playing.
    fn finish_seek(&mut self, seek: SeekTarget, landing: Option<Duration>) {
        let now = Instant::now();
        self.last_seek_released_at = Some(now);
        #[cfg(feature = "profiling-logs")]
        self.log_seek_hold_release(seek.position);
        if let Some(landing) = landing {
            // A paused scrub cue can land on a frame boundary. Keep the
            // marker on that sample so the first Play just resumes. A
            // click elsewhere while the cue was pending takes precedence.
            if seek.cue
                && self.snapshot.state == PlaybackState::Paused
                && self.snapshot.playback_marker == Some(seek.position)
            {
                self.snapshot.playback_marker = Some(landing);
            }
            let advancing = self.pipeline_advancing();
            self.set_position_sample(landing, advancing);
        } else {
            // Playback goes on where the pipeline is, which is the start of
            // the track for a restarted run.
            self.sample_pipeline_position();
        }
        if self.playing_state_requested_at.is_some() {
            // The pipeline goes on to Playing now that the seek is done.
            self.playing_state_requested_at = Some(now);
        }
        if seek.serial != 0 {
            self.snapshot.seek_serial = self.snapshot.seek_serial.max(seek.serial);
        }
        // While scrubbing, the paused pipeline can still land an earlier
        // seek or cue. Its position no longer drives the view or analysis.
        if self.scrub.is_none() && (seek.serial != 0 || seek.cue) {
            if let Some(position) = landing {
                if seek.serial != 0 {
                    self.snapshot.seek_landed_serial = seek.serial;
                }
                let _ = self.event_tx.send(PlaybackEvent::Seeked { position });
            }
        }
        if self.restarting() {
            self.restart = None;
            if self.snapshot.state == PlaybackState::Playing {
                self.start_playing_restarted(seek.position.is_zero());
            } else {
                self.playing_state_requested_at = None;
            }
        }
        self.emit_snapshot();
    }

    /// Drop seeks that wait for the pipeline, because the track changed or
    /// playback stopped. Every seek received so far is done with.
    fn abandon_seeks(&mut self) {
        self.queued_seek = None;
        self.seek_in_flight = None;
        if self.locating.take().is_some() {
            self.locate_generation += 1;
            self.locator.cancel(self.locate_generation);
        }
        self.located = None;
        self.restart = None;
        self.release_handoffs();
        self.release_stream_ends();
        self.snapshot.seek_serial = self.seek_requests;
    }

    /// Drop every staged successor so the committed track stays current.
    /// `current_continues` tells analysis whether the committed track
    /// keeps playing, so a prepared spectrogram continuation is restarted
    /// rather than superseded.
    ///
    /// When the result reports a successor handed to the pipeline, the
    /// caller must either restart the committed track with
    /// `restart_at_current_position` or switch tracks before playback
    /// continues.
    fn cancel_pending_advance(&mut self, current_continues: bool) -> Option<CancelledAdvance> {
        let cancelled = self.queue_state.lock().ok().and_then(|mut queue| {
            if !current_continues {
                self.snapshot.stop_after_current = false;
                let _ = queue.set_stop_after_current(false);
            }
            queue.cancel_pending()
        });
        self.release_staged_spectrogram(cancelled, current_continues);
        cancelled
    }

    /// Continue the committed track after a queue or setting change dropped
    /// staged successors.
    fn continue_after_cancelled_advance(&mut self, cancelled: Option<CancelledAdvance>) {
        self.release_staged_spectrogram(cancelled, true);
        if cancelled.is_some_and(|cancelled| cancelled.handed_to_pipeline) {
            self.restart_at_current_position();
        }
    }

    /// Restart the committed track in a new pipeline run without the
    /// successors the pipeline was given: where it plays now, or at the
    /// target of a seek that waits.
    fn restart_at_current_position(&mut self) {
        if self.restart != Some(RunRestart::Prerolling) {
            // A run that prerolls has not been given a successor.
            self.restart = Some(RunRestart::Required);
        }
        if let Some(seek) = self.seek_in_flight.take() {
            // The old run's seek is redone in the new run.
            self.queued_seek.get_or_insert(seek);
        }
        if self.queued_seek.is_some() {
            self.issue_queued_seek();
            return;
        }
        let position = self.current_track_position();
        self.queue_seek(SeekTarget {
            position,
            serial: 0,
            cue: false,
        });
    }

    /// Start a new pipeline run of the current track that prerolls in
    /// Paused, without the successors the old run was given. Once it has
    /// prerolled, it takes the queued seek, and it plays once that seek has
    /// landed. Stream ends stay held until then; see `issue_queued_seek`.
    fn restart_for_seek(&mut self) {
        let Some((path, uri)) = self
            .snapshot
            .current
            .clone()
            .and_then(|path| file_uri(&path).map(|uri| (path, uri)))
        else {
            self.abandon_seeks();
            return;
        };
        self.mute();
        let _ = self.set_pipeline_state(gst::State::Null);
        self.apply_output_device();
        let _ = self.set_pipeline_state(gst::State::Ready);
        // Also drops a successor staged while the old run was stopping.
        self.begin_pipeline_run(true);
        self.set_run_uri(&path, &uri);
        self.restart = Some(RunRestart::Prerolling);
        // A run that never prerolls is reported like one that never plays.
        // The seek it then takes is not timed.
        self.playing_state_requested_at = Some(Instant::now());
        // A failure posts an error, which ends the restart.
        if matches!(
            self.set_pipeline_state(gst::State::Paused),
            Ok(gst::StateChangeSuccess::Success | gst::StateChangeSuccess::NoPreroll)
        ) {
            // Prerolled at once, so no async-done follows.
            self.handle_async_done();
        }
    }

    /// Set the restarted run playing, which prerolled with the output
    /// silenced: from the start of its track at once if the output applies
    /// the volume as it plays, which then reaches the held buffer too;
    /// otherwise with the fade-in from silence of a track start.
    fn start_playing_restarted(&mut self, from_track_start: bool) {
        if from_track_start && self.output_applies_volume() == Some(true) {
            self.begin_track_start();
        }
        let _ = self.set_pipeline_state(gst::State::Playing);
        self.playing_state_requested_at = Some(Instant::now());
        if self.output_silenced() {
            self.begin_startup_ramp();
        } else {
            // Re-asserted after the state change, as `play` does.
            self.write_applied_volume();
        }
    }

    /// Whether the output applies the volume itself as it plays, as a sink
    /// that controls the volume of its stream does: pulsesink, through the
    /// sound server. Playsink then gives the volume to that sink, which it
    /// finds the way this does, and adds no volume element of its own.
    /// Applied as the output plays, a change reaches the audio that the
    /// paused output holds: the buffer it prerolled, and what it buffered
    /// before. Otherwise playsink applies the volume in an element before
    /// the output, to each buffer as it passes, and a change made while
    /// paused does not reach the audio that the output holds.
    ///
    /// Asked of the output as it is now, and `None` until it has picked its
    /// sink: autoaudiosink picks it as it leaves Null, and playsink sets the
    /// output up, from Null, as each run prerolls, asking it again.
    fn output_applies_volume(&self) -> Option<bool> {
        let Some(sink) = self.playbin.property::<Option<gst::Element>>("audio-sink") else {
            return Some(false);
        };
        if sink.current_state() < gst::State::Ready {
            return None;
        }
        let stream_volume = gstreamer_audio::StreamVolume::static_type();
        Some(match sink.downcast_ref::<gst::Bin>() {
            Some(bin) => bin.by_interface(stream_volume).is_some(),
            None => sink.type_().is_a(stream_volume),
        })
    }

    /// Whether the paused pipeline plays from the start of its track once it
    /// plays: where the newest seek that waits or is in flight goes, or
    /// where it rests.
    fn resumes_at_track_start(&self) -> bool {
        self.queued_seek
            .or(self.seek_in_flight)
            .map_or(self.snapshot.position, |seek| seek.position)
            .is_zero()
    }

    /// Bring the output to the volume for a new pipeline run that plays the
    /// current track from its start, and holds no buffer prerolled at
    /// another gain: at once, so the track's own attack is heard as
    /// recorded. An AC3/DTS decoder produces garbage frames as it starts,
    /// so those tracks still hold silence and fade in.
    fn begin_track_start(&mut self) {
        if self
            .snapshot
            .current
            .as_deref()
            .is_some_and(is_raw_surround_file)
        {
            self.begin_startup_ramp();
            return;
        }
        self.applied_volume = self.target_volume;
        self.write_applied_volume();
        self.output_rise = OutputRise::Steady;
        self.startup_ramp_hold_left = None;
        self.volume_ramp_tick_at = None;
    }

    /// Silence the output and fade the current track in from silence.
    fn begin_startup_ramp(&mut self) {
        self.applied_volume = 0.0;
        self.write_applied_volume();
        self.output_rise = OutputRise::StartupFade;
        // The fade-in starts its own clock. Otherwise the first step would
        // count the time since a running fade last stepped, which can span
        // a track switch, and jump to the target.
        self.volume_ramp_tick_at = None;
        // AC3/DTS decoders produce garbage frames during startup: hold
        // silence until the decoder has stabilised. Other codecs produce
        // clean output immediately, so skip the hold to avoid swallowing
        // the start of the track.
        self.startup_ramp_hold_left = self
            .snapshot
            .current
            .as_deref()
            .is_some_and(is_raw_surround_file)
            .then_some(RAW_SURROUND_START_HOLD);
    }

    fn hold_stream_ends(&self) {
        if let Ok(mut stream_ends) = self.stream_ends.lock() {
            stream_ends.hold();
        }
    }

    fn release_stream_ends(&self) {
        if let Ok(mut stream_ends) = self.stream_ends.lock() {
            stream_ends.release();
        }
    }

    fn hold_handoffs(&self) {
        if let Ok(mut queue) = self.queue_state.lock() {
            queue.hold_handoffs();
        }
    }

    fn release_handoffs(&self) {
        if let Ok(mut queue) = self.queue_state.lock() {
            queue.release_handoffs();
        }
    }

    /// Change the state of the pipeline once no source sets up the type it
    /// found, which also holds back the type finding of the sources of a
    /// new run (see `SourceActivation`), or end the run at Ready or Null
    /// (see `InputSwitches::end_run`).
    fn set_pipeline_state(
        &mut self,
        state: gst::State,
    ) -> Result<gst::StateChangeSuccess, gst::StateChangeError> {
        let change = || self.source_activation.set_state(&self.playbin, state);
        if state <= gst::State::Ready {
            let result = self.input_switches.end_run(change);
            // The output sets up its sink again for the next run, and
            // autoaudiosink makes a new one, which starts at its own volume.
            // Playsink gives that sink the volume set since the run ended,
            // but not one set before, which went to the old sink. So also
            // a mute set elsewhere, which the new stream keeps.
            self.write_applied_volume();
            if self.stream_muted {
                self.write_stream_mute();
            }
            result
        } else {
            let result = change();
            self.note_run_opened();
            result
        }
    }

    /// Record what the source of a run that the pipeline has just started
    /// found at its file; see `OpenedStream`. Later state changes of the run
    /// find its stream opened.
    fn note_run_opened(&mut self) {
        let Some(stream) = self
            .stream_durations
            .lock()
            .ok()
            .and_then(|mut durations| durations.run_opened())
        else {
            return;
        };
        record_opened(&stream);
        // A restart for a seek keeps the same play. Reopening its path
        // must not transfer its position to an unrelated replacement.
        if self.snapshot.state == PlaybackState::Stopped
            || self
                .snapshot
                .recording
                .as_ref()
                .is_none_or(|old| old.version() == stream.recording.version())
        {
            self.snapshot.recording = Some(stream.recording);
        }
    }

    /// Give the stopped pipeline the current track at `path`, which starts
    /// the next run.
    fn set_run_uri(&self, path: &Path, uri: &str) {
        if let Ok(mut durations) = self.stream_durations.lock() {
            durations.start_run(path.to_path_buf());
        }
        // The queue's committed track is the one the run plays, also when
        // a restart drops a successor that has started at the output.
        let pick = self
            .queue_state
            .lock()
            .map_or(TrackPick::default(), |queue| queue.current_pick());
        self.gain_stage.start_run(pick, &self.snapshot);
        if crate::video::is_video(path) {
            self.playbin.set_property(
                "uri",
                super::video_source::uri(uri, self.snapshot.audio_track),
            );
        } else {
            self.playbin.set_property("uri", uri);
        }
    }

    /// Account for a new pipeline run after the pipeline was stopped:
    /// discard the previous run's bus messages, streams, and staged
    /// successors. Unless the current track continues in the new run,
    /// also drop the seeks that wait.
    fn begin_pipeline_run(&mut self, current_continues: bool) {
        if !current_continues {
            self.scrub = None;
            self.snapshot.replace_marker(None);
            self.snapshot.scrub_travel = Duration::ZERO;
        }
        if let Some(bus) = self.playbin.bus() {
            // Taken rather than flushed, to count them; see `BusCount`.
            while bus.pop().is_some() {
                self.count_bus_message_taken();
            }
        }
        if !current_continues {
            self.abandon_seeks();
            // The run that applied it is over; the next one reports its own.
            self.snapshot.replay_gain = None;
        }
        self.awaiting_run_stream_start = true;
        self.last_stream_group = None;
        self.missing_plugin = None;
        if let Ok(mut durations) = self.stream_durations.lock() {
            durations.clear();
        }
        let _ = self.cancel_pending_advance(current_continues);
    }

    /// Tell analysis that a prepared spectrogram continuation will not be
    /// used. When the current track continues, analysis restarts its
    /// session because the worker may already decode the dropped file;
    /// otherwise the following `SetTrack` or stop supersedes it.
    fn release_staged_spectrogram(
        &self,
        cancelled: Option<CancelledAdvance>,
        current_continues: bool,
    ) {
        if !cancelled.is_some_and(|cancelled| cancelled.staged_spectrogram) {
            return;
        }
        let _ = self.analysis_tx.send(if current_continues {
            AnalysisCommand::CancelStagedContinuation
        } else {
            AnalysisCommand::ClearStagedContinuation
        });
    }

    /// Commit a staged successor when the pipeline reports its stream.
    fn handle_stream_start(&mut self, group: Option<gst::GroupId>) {
        if group.is_some() && group == self.last_stream_group {
            return;
        }
        self.last_stream_group = group;
        if std::mem::take(&mut self.awaiting_run_stream_start) {
            if self.refresh_duration() {
                self.emit_snapshot();
            }
            return;
        }
        let committed = self.queue_state.lock().ok().and_then(|mut queue| {
            let committed = queue.commit_gapless()?;
            // Under the queue lock, so that the streams stay in step with
            // the successors that about-to-finish hands over.
            if let Ok(mut durations) = self.stream_durations.lock() {
                durations.commit();
            }
            Some(committed)
        });
        if let Some(committed) = committed {
            self.commit_gapless_successor(committed);
            // The previous track played to its end.
            self.reset_failures();
        }
    }

    fn commit_gapless_successor(&mut self, committed: CommittedAdvance) {
        self.refresh_play_next();
        let track_token = self.advance_track_token();
        // Until the output applies the successor's segment, the pipeline
        // reports the previous track's position, and the successor is at
        // its start.
        let position = self
            .query_pipeline_position()
            .filter(|(_, current_stream)| *current_stream)
            .map_or(Duration::ZERO, |(position, _)| position);
        let mut sampled_at = (self.clock)();
        // The successor's stream starts while the end of the previous track
        // is still to be heard, and its position stays at its start until
        // then.
        if position.is_zero() && self.snapshot.position_advancing {
            sampled_at = gapless_successor_start(
                self.snapshot.position,
                self.snapshot.position_sampled_at,
                self.snapshot.duration,
                sampled_at,
            );
        }
        // A seek for the previous track no longer applies.
        self.abandon_seeks();
        self.clear_recent_seek_trace();
        self.snapshot
            .enter_source(committed.index, &TrackChangeKind::Gapless);
        self.snapshot.current = Some(committed.path.clone());
        self.snapshot.recording = self
            .stream_durations
            .lock()
            .ok()
            .and_then(|durations| durations.streams.front()?.opened.clone());
        self.snapshot.current_file = self
            .snapshot
            .recording
            .as_ref()
            .and_then(Recording::version)
            .and_then(FileStamp::from_version);
        self.snapshot.audio_track = self.queue_state.lock().map_or(0, |q| q.audio_track());
        self.snapshot.current_queue_index = Some(committed.index);
        self.snapshot.track_token = track_token;
        let advancing = self.pipeline_advancing();
        self.set_position_sample_at(position, sampled_at, advancing);
        self.snapshot.duration = self.current_duration().unwrap_or(Duration::ZERO);
        self.snapshot.current_bitrate_kbps = None;
        // A prepared spectrogram continuation is consumed by the gapless
        // `SetTrack` that the bridge sends for this event.
        self.emit_track_changed(
            committed.path,
            committed.index,
            TrackChangeKind::Gapless,
            track_token,
        );
    }

    /// Duration of the current track. Once the pipeline was given a
    /// successor, its duration query switches to the successor when the
    /// decoder links it, which can be long before the successor is audible
    /// and is not announced. The duration the current stream's parser last
    /// reported is used then.
    fn current_duration(&self) -> Option<Duration> {
        if self
            .snapshot
            .current
            .as_deref()
            .is_some_and(crate::video::is_video)
        {
            let sink = self
                .playbin
                .property::<Option<gst::Element>>("audio-sink")?;
            return crate::video::duration(&sink.static_pad("sink")?);
        }
        let handed = self
            .queue_state
            .lock()
            .map_or(true, |queue| queue.successor_handed_to_pipeline());
        let reported = || self.stream_durations.lock().ok()?.current();
        if handed {
            reported()
        } else {
            self.playbin
                .query_duration::<gst::ClockTime>()
                .map(|duration| Duration::from_nanos(duration.nseconds()))
                .or_else(reported)
        }
    }

    /// Update the duration of the current track. Returns whether it changed.
    fn refresh_duration(&mut self) -> bool {
        let Some(duration) = self
            .current_duration()
            .filter(|duration| *duration != self.snapshot.duration)
        else {
            return false;
        };
        self.snapshot.duration = duration;
        true
    }

    /// Set the output to `applied_volume`.
    fn write_applied_volume(&self) {
        let gain = f64::from(self.applied_volume);
        self.stream_volume.write(gain, self.stream_muted, || {
            self.playbin.set_property("volume", gain);
        });
    }

    /// Mute or unmute the output's stream as `stream_muted` says.
    fn write_stream_mute(&self) {
        let muted = self.stream_muted;
        self.stream_volume
            .write(f64::from(self.applied_volume), muted, || {
                self.playbin.set_property("mute", muted);
            });
    }

    fn set_volume(&mut self, level: f32) {
        self.volume_commands += 1;
        // Newer than anything a sink has read of its stream so far, also
        // while a fade has yet to write it: such a read is not taken in
        // after this volume, and the `OutsideVolume` of one read later
        // follows this command.
        self.stream_volume
            .mark(f64::from(self.applied_volume), self.stream_muted);
        if self.stream_muted {
            // The volume the user sets plays, also where the stream was
            // muted elsewhere.
            self.stream_muted = false;
            self.write_stream_mute();
        }
        self.snapshot.volume = level.clamp(0.0, 1.0);
        self.target_volume = super::volume_level_to_gain(self.snapshot.volume);
        if self.applies_volume_while_paused() {
            // Nothing plays to fade, and the output applies the volume to
            // the audio it holds too, so playback resumes at the volume:
            // muted, a resume plays no sample at the old volume.
            self.applied_volume = self.target_volume;
            self.volume_ramp_tick_at = None;
            self.write_applied_volume();
        } else if (self.target_volume - self.applied_volume).abs() <= f32::EPSILON
            && !self.output_silenced()
            && self.startup_ramp_hold_left.is_none()
            && self.output_applies_volume() == Some(true)
        {
            // At the volume already, so no fade writes it. The stream can
            // have been changed elsewhere since the engine last wrote it,
            // by a change whose report the mark above set aside, and that
            // need not be told again: the user's volume is the newer.
            self.write_applied_volume();
        }
        self.emit_snapshot();
    }

    /// Take in what an output's sink read of its stream: a volume or mute
    /// set elsewhere, such as with Plasma's per-app volume slider, becomes
    /// the user's volume, as if set in the app. The stream already plays
    /// at it, so it applies at once, ending a fade toward the volume
    /// before. An output silenced until its run plays, or holding the
    /// silence of a track start, stays silent, and comes up to the new
    /// volume as it would have to the old one. A mute is shown as the
    /// volume 0; the stream keeps its volume, which the unmute brings
    /// back.
    fn handle_stream_volume(&mut self, report: StreamVolumeReport) {
        let StreamVolumeChange::Outside { gain, muted } = self.stream_volume.classify(report)
        else {
            return;
        };
        self.stream_volume.adopt(gain, muted);
        self.stream_muted = muted;
        #[allow(clippy::cast_possible_truncation)]
        let level = (stream_volume::gain_to_level(gain) as f32).clamp(0.0, 1.0);
        self.target_volume = super::volume_level_to_gain(level);
        if self.output_silenced() || self.startup_ramp_hold_left.is_some() {
            // Silent again until the run plays.
            self.write_applied_volume();
        } else {
            self.applied_volume = self.target_volume;
            self.end_startup_fade();
            self.volume_ramp_tick_at = None;
        }
        let shown = if muted { 0.0 } else { level };
        if (shown - self.snapshot.volume).abs() > f32::EPSILON {
            self.snapshot.volume = shown;
            let _ = self.event_tx.send(PlaybackEvent::OutsideVolume {
                level: shown,
                set_volume_commands: self.volume_commands,
            });
            self.emit_snapshot();
        }
    }

    /// Take in every report of the stream volume that waits.
    fn handle_stream_volume_reports(&mut self) {
        while let Ok(report) = self.stream_volume_rx.try_recv() {
            self.handle_stream_volume(report);
        }
    }

    /// Whether a volume change applies at once rather than when playback
    /// resumes: while paused, with an output that applies the volume as it
    /// plays, and with the output at the volume rather than silenced for a
    /// run or held for a fade-in. A fade-in that the pause interrupted
    /// rises on from where it got to when playback resumes, to a higher
    /// volume, but a lower one, such as a mute, applies at once: the output
    /// would otherwise play the audio it holds at the louder level first.
    /// Otherwise the change waits, and the output fades to it once it plays
    /// (see `play`): the audio a paused output holds, which the change would
    /// not reach, plays first.
    fn applies_volume_while_paused(&self) -> bool {
        self.snapshot.state == PlaybackState::Paused
            && self.startup_ramp_hold_left.is_none()
            && match self.output_rise {
                OutputRise::Steady => true,
                OutputRise::StartupFade => self.target_volume < self.applied_volume,
                OutputRise::Silenced | OutputRise::SilencedUntilPreroll => false,
            }
            && self.output_applies_volume() == Some(true)
    }

    fn select_audio_track(&mut self, token: u64, number: u32) {
        let Some(path) = self.snapshot.current.clone() else {
            return;
        };
        if token != self.snapshot.track_token
            || !crate::video::is_video(&path)
            || number == self.snapshot.audio_track
        {
            return;
        }
        // A stopped play has no playing-row marker. Its queue cursor
        // still identifies the row, including after a missing decoder.
        let Some(index) = self.queue_state.lock().ok().and_then(|mut queue| {
            let index = queue.current_index()?;
            if queue.path_at(index) != Some(&path) {
                return None;
            }
            queue.set_audio_track(number);
            Some(index)
        }) else {
            return;
        };
        self.finish_scrub(false);
        self.reset_failures();
        self.snapshot.audio_track = number;
        self.reset_channel_mute_state();
        self.snapshot
            .enter_source(index, &TrackChangeKind::AudioTrack);
        self.snapshot.current_bitrate_kbps = None;
        self.snapshot.duration = Duration::ZERO;
        let token = self.advance_track_token();
        self.snapshot.track_token = token;
        if self.snapshot.state != PlaybackState::Stopped {
            self.restart = Some(RunRestart::Required);
            self.restart_at_current_position();
        }
        self.emit_track_changed(path, index, TrackChangeKind::AudioTrack, token);
    }

    fn set_repeat_mode(&mut self, mode: RepeatMode) {
        let cancelled = if let Ok(mut state) = self.queue_state.lock() {
            let cancelled = state.set_repeat_mode(mode);
            self.snapshot.repeat_mode = state.repeat_mode();
            cancelled
        } else {
            self.snapshot.repeat_mode = mode;
            None
        };
        self.continue_after_cancelled_advance(cancelled);
        self.emit_snapshot();
    }

    fn set_shuffle(&mut self, enabled: bool) {
        let cancelled = if let Ok(mut state) = self.queue_state.lock() {
            let cancelled = state.set_shuffle_enabled(enabled);
            self.snapshot.shuffle_enabled = state.shuffle_enabled();
            cancelled
        } else {
            self.snapshot.shuffle_enabled = enabled;
            None
        };
        self.continue_after_cancelled_advance(cancelled);
        self.emit_snapshot();
    }

    /// Whether the output is silenced for a run; see `OutputRise::Silenced`.
    fn output_silenced(&self) -> bool {
        matches!(
            self.output_rise,
            OutputRise::Silenced | OutputRise::SilencedUntilPreroll
        )
    }

    /// Whether the output fades in with the fade-in of a start.
    fn startup_gain_ramp(&self) -> bool {
        self.output_rise == OutputRise::StartupFade
    }

    /// End the fade-in of a start, leaving an output that is silenced for
    /// a run silenced.
    fn end_startup_fade(&mut self) {
        if self.output_rise == OutputRise::StartupFade {
            self.output_rise = OutputRise::Steady;
        }
    }

    /// Whether the engine loop must wake on [`VOLUME_RAMP_TICK`] to drive a
    /// silence hold or fade.
    fn volume_ramp_pending(&self) -> bool {
        !self.output_silenced()
            && !self.startup_fade_held()
            && (self.startup_ramp_hold_left.is_some()
                || ((self.target_volume - self.applied_volume).abs() > f32::EPSILON
                    && self.snapshot.state == PlaybackState::Playing))
    }

    /// Whether the fade-in of a track start, and its silence hold, wait for
    /// the pipeline to play. Until the playbin confirms Playing, and while
    /// playback is paused, no sample reaches the output. A pipeline slow to
    /// start, such as under load, would otherwise reach the end of the hold
    /// or fade before its first sample did. The bus wakes the engine when
    /// the pipeline plays.
    fn startup_fade_held(&self) -> bool {
        (self.startup_gain_ramp() || self.startup_ramp_hold_left.is_some())
            && (self.snapshot.state != PlaybackState::Playing
                || self.playing_state_requested_at.is_some())
    }

    /// Advance the volume fade to `now`, respecting the optional silence hold
    /// for AC3/DTS decoder stabilisation.  The engine loop calls this after
    /// every wake-up, so fade speed depends on elapsed time, not on how often
    /// commands or bridge polls arrive.  Fades run on the volume-level scale,
    /// so they sound even.
    fn poll_volume_ramp(&mut self, now: Instant) {
        if self.output_silenced() || self.startup_fade_held() {
            self.volume_ramp_tick_at = None;
            return;
        }
        // Startup silence hold: keep volume at zero until the decoder has
        // played long enough to stabilise (prevents AC3/DTS garbage frames
        // from reaching the speakers). The first step of the hold only
        // starts its clock.
        if let Some(left) = self.startup_ramp_hold_left {
            let held = self
                .volume_ramp_tick_at
                .replace(now)
                .map_or(Duration::ZERO, |previous| {
                    now.saturating_duration_since(previous)
                });
            if let Some(left) = left.checked_sub(held).filter(|left| !left.is_zero()) {
                self.startup_ramp_hold_left = Some(left);
                if self.applied_volume != 0.0 {
                    self.applied_volume = 0.0;
                    self.write_applied_volume();
                }
                return;
            }
            self.startup_ramp_hold_left = None;
            self.volume_ramp_tick_at = None;
        }

        if !self.volume_ramp_pending() {
            self.end_startup_fade();
            self.volume_ramp_tick_at = None;
            return;
        }
        // The first step of a fade only starts its clock.
        let Some(previous_tick) = self.volume_ramp_tick_at.replace(now) else {
            return;
        };
        let full_scale = if self.startup_gain_ramp() {
            STARTUP_FADE_FULL_SCALE
        } else {
            VOLUME_FADE_FULL_SCALE
        };
        if let Some(level) = step_volume_level(
            super::volume_gain_to_level(self.applied_volume),
            super::volume_gain_to_level(self.target_volume),
            now.saturating_duration_since(previous_tick),
            full_scale,
        ) {
            self.applied_volume = super::volume_level_to_gain(level);
        } else {
            self.applied_volume = self.target_volume;
            self.end_startup_fade();
            self.volume_ramp_tick_at = None;
        }
        self.write_applied_volume();
    }

    fn poll(&mut self) {
        if self.snapshot.state == PlaybackState::Stopped
            && !self.startup_gain_ramp()
            && self.startup_ramp_hold_left.is_none()
        {
            return;
        }

        let mut snapshot_changed = false;
        if !self.seek_pending() && self.snapshot.state != PlaybackState::Stopped {
            #[cfg(feature = "profiling-logs")]
            let previous = self.snapshot.position;
            snapshot_changed |= self.sample_pipeline_position();
            #[cfg(feature = "profiling-logs")]
            if previous != self.snapshot.position {
                self.log_position_sample(gst_position_trace(previous, self.snapshot.position));
            }
        }
        if self.snapshot.state != PlaybackState::Stopped || self.snapshot.duration == Duration::ZERO
        {
            snapshot_changed |= self.refresh_duration();
        }
        snapshot_changed |= self.follow_output_mix();
        snapshot_changed |= self.follow_replay_gain();
        if self.check_stuck_state_change() {
            // Pipeline was stuck; recovery already emitted a snapshot.
            return;
        }
        if snapshot_changed {
            self.emit_snapshot();
        }
    }

    /// Maximum time to wait for `GStreamer` to confirm the Playing state
    /// change via a bus `StateChanged` message.  If this expires, the
    /// pipeline is stuck (e.g. audio backend failed to negotiate) and
    /// we advance to the next track.
    const PLAYING_STATE_TIMEOUT: Duration = Duration::from_secs(5);

    /// When the run asked to play, or to preroll for a seek, counts as
    /// stuck unless it has got there; see `check_stuck_state_change`.
    fn stuck_state_change_due(&self) -> Option<Instant> {
        // A seek can take long, such as an accurate seek in a long file
        // without an index, and the pipeline plays only once it has landed.
        // A seek that fails posts an error.
        // So can finding the frame a FLAC seek starts from. Either ends
        // with a bus message or a location, which wake the engine.
        if self.seek_in_flight.is_some() || self.locating.is_some() {
            return None;
        }
        Some(self.playing_state_requested_at? + self.playing_state_timeout)
    }

    /// Returns `true` if the pipeline was stuck and recovery was attempted.
    fn check_stuck_state_change(&mut self) -> bool {
        if self
            .stuck_state_change_due()
            .is_none_or(|due| Instant::now() < due)
        {
            return false;
        }
        let current_path = self.snapshot.current.as_ref().map_or("?", |p| {
            p.file_name().unwrap_or_default().to_str().unwrap_or("?")
        });
        eprintln!(
            "[ferrous] pipeline stuck: Playing state not confirmed within {}s for {current_path}, advancing",
            self.playing_state_timeout.as_secs(),
        );
        let (file, detail) = match self.missing_plugin.take() {
            Some(missing) => (missing.file, missing_plugin_detail(&missing.description)),
            None => (
                None,
                format!(
                    "playback did not start within {} s",
                    self.playing_state_timeout.as_secs()
                ),
            ),
        };
        self.fail_track(file, detail, false);
        true
    }

    /// Forget earlier failures: a track played to its end, or a command
    /// started or navigated playback.
    fn reset_failures(&mut self) {
        self.consecutive_failures = 0;
        self.missing_on_open = None;
        self.stalled_file = None;
        if let Ok(mut queue) = self.queue_state.lock() {
            queue.clear_failed();
        }
    }

    /// Tell the user about each file of a source that stopped which has not
    /// been closed for `release_report_after` at `now`, behind a read or in
    /// its close. Playback has gone on without it; the file stays open.
    fn report_unreleased(&self, now: Instant) {
        for path in self.releases.overdue(now, self.release_report_after) {
            eprintln!(
                "[ferrous] {} has not been closed for {:.1} s",
                path.display(),
                self.release_report_after.as_secs_f64()
            );
            self.report_failure(
                Some(path),
                format!(
                    "reading or closing it has not finished for {} s, so its drive or network \
                     share may not be responding",
                    self.release_report_after.as_secs()
                ),
                PlaybackErrorOutcome::NotReleased,
            );
        }
    }

    fn report_failure(&self, path: Option<PathBuf>, detail: String, outcome: PlaybackErrorOutcome) {
        let _ = self.event_tx.send(PlaybackEvent::Error(PlaybackError {
            path,
            detail,
            outcome,
        }));
    }

    /// Apply renames of files on disk to the queue and the snapshot.
    ///
    /// The pipeline has opened every file it was given; see `OpenedStream`.
    /// A file it opened before the rename plays on, as the open file
    /// follows the rename, also when a tag save replaced it before. One
    /// whose old path it opened after the rename is another file or none,
    /// so the track is given to the pipeline again at its new path: the
    /// current track starts over, and a successor is dropped from the
    /// pipeline, to be handed over again. A current track that already
    /// failed that way is started again.
    fn remap_paths(&mut self, renames: &PathRenames) {
        let renamed_inputs = self
            .queue_state
            .lock()
            .ok()
            .map(|mut queue| {
                // Under the queue lock, which a successor is staged and
                // handed over under, so the streams match the queue's rows.
                let opened = self
                    .stream_durations
                    .lock()
                    .map(|durations| durations.opened_files())
                    .unwrap_or_default();
                let moved: Vec<_> = opened
                    .into_iter()
                    .filter_map(|(position, serial, found)| {
                        let mut path = queue.path_in_pipeline(position)?;
                        super::remap_path(&mut path, renames).then_some(RenamedInput {
                            position,
                            serial,
                            path,
                            found,
                        })
                    })
                    .collect();
                queue.remap_paths(renames);
                moved
            })
            .unwrap_or_default();
        let renamed_current = self
            .snapshot
            .current
            .as_mut()
            .is_some_and(|current| super::remap_path(current, renames));
        // Acknowledge before the first event with the new paths.
        let _ = self.event_tx.send(PlaybackEvent::PathsRemapped);

        if self.retry_missing_on_open(renames) {
            return;
        }
        // Outside the queue lock, and once for each path: in Repeat-One the
        // current track and its replay read the same file.
        let mut files = HashMap::new();
        let misread = renamed_inputs
            .iter()
            .filter(|input| {
                let file = *files
                    .entry(input.path.as_path())
                    .or_insert_with(|| file_id(&input.path));
                input.misread(file)
            })
            .map(|input| input.position)
            .min();
        let Some(misread) = misread else {
            // The pipeline reads on from the files it opened, which are at
            // their new paths now.
            self.follow_renames(&renamed_inputs);
            if renamed_current {
                self.emit_snapshot();
            }
            return;
        };
        if misread == 0 {
            let current = self
                .queue_state
                .lock()
                .ok()
                .and_then(|queue| Some((queue.current()?, queue.current_index()?)));
            if let Some((path, index)) = current {
                // Also drops the successors handed over after it.
                self.switch_to_path(path, index, TrackChangeKind::Manual, false);
            }
        } else {
            let cancelled = self
                .queue_state
                .lock()
                .ok()
                .and_then(|mut queue| queue.cancel_pending());
            self.continue_after_cancelled_advance(cancelled);
            self.emit_snapshot();
        }
    }

    /// The streams of `inputs` read on from the files they opened, which
    /// were renamed, so that saves at the new paths replace them.
    fn follow_renames(&self, inputs: &[RenamedInput]) {
        // Resolved outside the lock, because that reads the file system.
        let renamed: Vec<_> = inputs
            .iter()
            .map(|input| (input.serial, ResolvedPath::of(&input.path)))
            .collect();
        if let Ok(durations) = self.stream_durations.lock() {
            for (serial, path) in renamed {
                durations.renamed(serial, path);
            }
        }
    }

    /// Start the current track that the pipeline found missing again, if
    /// `renames` moved it to a file that is there. Returns whether it was
    /// started.
    fn retry_missing_on_open(&mut self, renames: &PathRenames) -> bool {
        let Some(missing) = self.missing_on_open.as_mut() else {
            return false;
        };
        if !super::remap_path(&mut missing.path, renames) || file_id(&missing.path).is_none() {
            return false;
        }
        let Some(missing) = self.missing_on_open.take() else {
            return false;
        };
        let target = self.queue_state.lock().ok().and_then(|mut queue| {
            // Rows may have moved since.
            if queue.path_at(missing.index) != Some(missing.path.as_path()) {
                return None;
            }
            queue.set_current(missing.index)
        });
        let Some(target) = target else {
            return false;
        };
        // The failures came from the old path.
        self.reset_failures();
        self.release_staged_spectrogram(target.cancelled, false);
        // Playback paused since stays paused. Playback that the failure
        // stopped starts as the track was started.
        let play = missing.play && self.snapshot.state != PlaybackState::Paused;
        self.switch_to_path(target.path, target.index, TrackChangeKind::Manual, play);
        true
    }

    /// Handle a track that cannot be played. `file` is the path that the
    /// pipeline was given for the input the failure came from, when known,
    /// and `detail` describes the failure. `not_found` tells that the
    /// pipeline found no file at that path.
    ///
    /// A failed successor is dropped and the current track plays on from
    /// where it is. A failed current track is skipped. Either way the failed
    /// track is not tried again at its current path until the failures end;
    /// after `MAX_CONSECUTIVE_FAILURES` failures in a row, playback stops.
    fn fail_track(&mut self, file: Option<PathBuf>, detail: String, not_found: bool) {
        self.playing_state_requested_at = None;
        self.consecutive_failures = self.consecutive_failures.saturating_add(1);
        // The input's place in the run identifies the track, because a
        // rename since the pipeline was given `file` can have moved that
        // path to another track. An unknown input is the committed track's.
        let position = file
            .as_deref()
            .and_then(|file| self.stream_durations.lock().ok()?.position(file))
            .unwrap_or(0);
        let successor_failed = position > 0;
        let mut missing = None;
        let failed = self
            .queue_state
            .lock()
            .ok()
            .and_then(|mut queue| {
                let path = queue.path_in_pipeline(position)?;
                // The pipeline was given an old path of a renamed file and
                // found nothing there, so the file is tried again at its
                // new path.
                let stale_path = not_found && file.as_ref().is_some_and(|file| *file != path);
                if !stale_path {
                    queue.mark_failed(path.clone());
                }
                if not_found && !successor_failed {
                    missing = queue.current_index().map(|index| MissingTrack {
                        path: path.clone(),
                        index,
                        play: self.snapshot.state == PlaybackState::Playing,
                    });
                }
                Some(path)
            })
            .or(file);
        if self.missing_on_open.is_none() {
            self.missing_on_open = missing;
        }

        if self.consecutive_failures >= MAX_CONSECUTIVE_FAILURES {
            self.stop_after_failure();
            let outcome = PlaybackErrorOutcome::StoppedAfterFailures(self.consecutive_failures);
            self.report_failure(failed, detail, outcome);
            self.emit_snapshot();
            return;
        }
        if successor_failed {
            // The pipeline stops at the end of the current track when its
            // successor fails, so restart the current track without it.
            let _ = self.cancel_pending_advance(true);
            self.restart_at_current_position();
            self.report_failure(failed, detail, PlaybackErrorOutcome::Skipped);
            self.emit_snapshot();
            return;
        }
        // Keep a failed video selected only if Audio Track offers a way
        // to play it. Query the pipeline outside the queue lock.
        let alternative = failed.as_deref().is_some_and(|path| {
            crate::video::is_video(path)
                && super::video_source::has_alternative(&self.playbin, path)
        });
        let next = if alternative {
            None
        } else {
            self.queue_state
                .lock()
                .ok()
                .and_then(|mut queue| queue.skip_failed_current())
        };
        if let Some(next) = next {
            self.report_failure(failed, detail, PlaybackErrorOutcome::Skipped);
            self.release_staged_spectrogram(next.cancelled, false);
            // Keeps a paused player paused.
            self.switch_to_path(next.path, next.index, TrackChangeKind::Natural, false);
        } else {
            self.stop_after_failure();
            self.report_failure(failed, detail, PlaybackErrorOutcome::Stopped);
            self.emit_snapshot();
        }
    }

    /// Tear down the faulted pipeline and stop on the current track.
    fn stop_after_failure(&mut self) {
        self.mute();
        let _ = self.set_pipeline_state(gst::State::Null);
        let _ = self.set_pipeline_state(gst::State::Ready);
        self.enter_stopped();
    }

    fn apply_step(&mut self, step: EngineStep) {
        if matches!(step, EngineStep::Seek { .. } | EngineStep::Navigate(_)) {
            self.finish_scrub(false);
        }
        match step {
            EngineStep::Command(cmd) => self.apply_command(cmd),
            EngineStep::Seek { position, requests } => self.seek(position, requests),
            EngineStep::Navigate(moves) => {
                self.reset_failures();
                self.navigate(&moves);
            }
        }
    }

    fn set_stop_after_current(&mut self, track_token: u64, enabled: bool) {
        let cancelled = self.queue_state.lock().ok().and_then(|mut queue| {
            super::set_stop_after_current(&mut queue, &mut self.snapshot, track_token, enabled)
        });
        self.continue_after_cancelled_advance(cancelled);
        self.emit_snapshot();
    }

    fn prepare_command(&mut self, cmd: &PlaybackCommand) -> bool {
        if cmd.interrupts_scrub() {
            self.finish_scrub(false);
        }
        let edits_queue = cmd.edits_queue();
        if edits_queue {
            self.snapshot.queue_commands += 1;
        }
        if matches!(
            cmd,
            PlaybackCommand::LoadQueue(_)
                | PlaybackCommand::LoadQueueAt { .. }
                | PlaybackCommand::PlayQueue(_)
                | PlaybackCommand::ClearQueue
                | PlaybackCommand::PlayAt(_)
                | PlaybackCommand::StartAt(_)
                | PlaybackCommand::JumpTo(_)
                | PlaybackCommand::Next
                | PlaybackCommand::Previous
                | PlaybackCommand::Play
                | PlaybackCommand::TogglePlayPause
                | PlaybackCommand::Stop
        ) {
            self.reset_failures();
        }
        edits_queue
    }

    fn apply_command(&mut self, cmd: PlaybackCommand) {
        let edits_queue = self.prepare_command(&cmd);
        match cmd {
            PlaybackCommand::LoadQueue(paths) => self.load_queue(paths, 0, false),
            PlaybackCommand::LoadQueueAt { paths, current } => {
                self.load_queue(paths, current, false);
            }
            PlaybackCommand::PlayQueue(paths) => self.load_queue(paths, 0, true),
            PlaybackCommand::AddToQueue(paths) => self.add_to_queue(paths, false),
            PlaybackCommand::AddToQueuePlayNext(paths) => self.add_to_queue(paths, true),
            PlaybackCommand::RemapPaths(renames) => self.remap_paths(&renames),
            PlaybackCommand::RestoreQueue {
                paths,
                current,
                play_next,
            } => self.restore_queue(paths, current, &play_next),
            PlaybackCommand::RemoveAt(idx) => self.remove_at(idx),
            PlaybackCommand::RemoveMany(indices) => self.remove_many(&indices),
            PlaybackCommand::MoveQueue { from, to } => self.move_queue_item(from, to),
            PlaybackCommand::ReorderQueue(order) => self.reorder_queue(&order),
            PlaybackCommand::InsertIntoQueue { at, paths } => self.insert_into_queue(at, paths),
            PlaybackCommand::ClearQueue => self.clear_queue(),
            PlaybackCommand::TogglePlayNext(rows) => {
                self.edit_play_next(|state| state.toggle_play_next(&rows));
            }
            PlaybackCommand::SetPlayNext(rows) => {
                self.edit_play_next(|state| state.set_play_next(rows));
            }
            PlaybackCommand::PlayAt(idx) => self.play_at(idx, false),
            PlaybackCommand::StartAt(idx) => self.play_at(idx, true),
            PlaybackCommand::JumpTo(idx) => self.jump_to(idx),
            PlaybackCommand::Next => self.navigate(&[true]),
            PlaybackCommand::Previous => self.navigate(&[false]),
            PlaybackCommand::SetPlaybackMarker {
                track_token,
                position,
            } => {
                self.snapshot.set_playback_marker(track_token, position);
                self.emit_snapshot();
            }
            PlaybackCommand::TogglePlayPause if self.snapshot.state == PlaybackState::Playing => {
                self.pause();
            }
            PlaybackCommand::Play | PlaybackCommand::TogglePlayPause => self.play_from_marker(),
            PlaybackCommand::Pause => self.pause(),
            PlaybackCommand::Stop => self.stop(),
            PlaybackCommand::SelectAudioTrack {
                track_token,
                number,
            } => self.select_audio_track(track_token, number),
            PlaybackCommand::Scrub(command) => self.scrub_command(command),
            PlaybackCommand::Seek(pos) => self.seek(pos, 1),
            PlaybackCommand::Cue { position, expected } => self.cue(position, expected),
            PlaybackCommand::SetVolume(volume) => self.set_volume(volume),
            PlaybackCommand::SetAudioOutput(output) => {
                self.route_output(output, self.routing.devices.clone());
            }
            PlaybackCommand::SetReplayGain(settings) => self.set_replay_gain(settings),
            PlaybackCommand::SetRepeatMode(mode) => self.set_repeat_mode(mode),
            PlaybackCommand::SetShuffle(enabled) => self.set_shuffle(enabled),
            PlaybackCommand::SetStopAfterCurrent {
                track_token,
                enabled,
            } => self.set_stop_after_current(track_token, enabled),
            PlaybackCommand::SetMoggMode { track_token, mode } => {
                if self.snapshot.set_mogg_mode(track_token, mode) {
                    self.gain_stage.set_channel_settings(&self.snapshot);
                    self.emit_snapshot();
                }
            }
            PlaybackCommand::ChannelPans(edit) => {
                if self.snapshot.adjust_pan(edit) {
                    self.gain_stage.set_channel_settings(&self.snapshot);
                    self.emit_snapshot();
                }
            }
            PlaybackCommand::ChannelLevels(edit) => {
                if self.snapshot.adjust_levels(edit) {
                    self.gain_stage.set_channel_settings(&self.snapshot);
                    self.emit_snapshot();
                }
            }
            PlaybackCommand::ToggleChannelMute(ch) => {
                let mut mix = self.output_mix.load();
                mix.toggle_mute(ch);
                self.output_mix.store(mix);
                self.follow_output_mix();
                self.emit_snapshot();
            }
            PlaybackCommand::SoloChannel(ch) => {
                let mut mix = self.output_mix.load();
                mix.toggle_solo(ch);
                self.output_mix.store(mix);
                self.follow_output_mix();
                self.emit_snapshot();
            }
            PlaybackCommand::Poll => self.poll(),
        }
        // The bridge takes the marks only from a snapshot that counts every
        // edit it sent, so each edit sends one, also those that change
        // nothing else the snapshot reports, such as an append.
        if edits_queue {
            self.emit_snapshot();
        }
    }

    fn drain_bus(&mut self, bus: &gst::Bus) {
        while let Some(msg) = self.take_bus_message(bus) {
            self.handle_bus_message(&msg);
        }
    }

    /// The next message on `bus`, also one its handler has seen that is not
    /// queued yet (see `BusCount`), or `None` once there is none.
    fn take_bus_message(&mut self, bus: &gst::Bus) -> Option<gst::Message> {
        let message = bus.pop().or_else(|| {
            let count = self.bus_count.as_mut()?;
            let posted = count.posted.load(Ordering::Acquire);
            if posted <= count.taken {
                return None;
            }
            let message = bus.timed_pop(BUS_QUEUE_WAIT);
            if message.is_none() {
                eprintln!(
                    "[ferrous] {} bus message(s) were not queued within {} s",
                    posted - count.taken,
                    BUS_QUEUE_WAIT.seconds()
                );
                count.taken = posted;
            }
            message
        });
        if message.is_some() {
            self.count_bus_message_taken();
        }
        message
    }

    fn count_bus_message_taken(&mut self) {
        if let Some(count) = &mut self.bus_count {
            count.taken += 1;
        }
    }

    fn handle_bus_message(&mut self, msg: &gst::Message) {
        match msg.view() {
            gst::MessageView::Buffering(buffering) => {
                let percent = buffering.percent();
                if percent < 100 {
                    if self.snapshot.state == PlaybackState::Playing && !self.buffering_active {
                        let _ = self.set_pipeline_state(gst::State::Paused);
                        self.buffering_active = true;
                    }
                } else if self.buffering_active {
                    self.buffering_active = false;
                    if self.snapshot.state == PlaybackState::Playing {
                        let _ = self.set_pipeline_state(gst::State::Playing);
                    }
                }
            }
            gst::MessageView::Eos(..) => {
                let successor = self
                    .queue_state
                    .lock()
                    .ok()
                    .and_then(|mut queue| queue.take_eos_successor());
                // The track played to its end.
                self.reset_failures();
                if let Some(successor) = successor {
                    self.release_staged_spectrogram(successor.released, false);
                    self.switch_to_path(
                        successor.path,
                        successor.index,
                        TrackChangeKind::Natural,
                        true,
                    );
                    return;
                }
                // Normal EOS: end of queue
                self.playing_state_requested_at = None;
                self.buffering_active = false;
                self.clear_recent_seek_trace();
                self.end_startup_fade();
                self.startup_ramp_hold_left = None;
                let _ = self.set_pipeline_state(gst::State::Ready);
                self.begin_pipeline_run(false);
                super::stop_snapshot_at_terminal_eos(&mut self.snapshot, (self.clock)());
                self.emit_snapshot();
            }
            gst::MessageView::StreamStart(stream_start) => {
                self.handle_stream_start(stream_start.group_id());
            }
            gst::MessageView::DurationChanged(_) => {
                if self.refresh_duration() {
                    self.emit_snapshot();
                }
            }
            gst::MessageView::Error(err) => self.handle_error_message(err),
            gst::MessageView::Element(element) => {
                if parsebin_stall::is_report(element) {
                    self.handle_stalled_stream(input_file(msg.src()));
                } else if let Ok(missing) = gst_pbutils::MissingPluginMessage::parse(msg) {
                    self.note_missing_plugin(&missing);
                }
            }
            gst::MessageView::Warning(warn) if vorbis_layout_warning(warn) => {
                gst::debug!(gst::CAT_DEFAULT, "Vorbis layout: {:?}", warn.debug());
            }
            gst::MessageView::Warning(warn) => {
                eprintln!(
                    "[ferrous] gstreamer warning from {:?}: {} ({:?})",
                    warn.src()
                        .map(gstreamer::prelude::GstObjectExt::path_string),
                    warn.error(),
                    warn.debug()
                );
            }
            gst::MessageView::AsyncDone(_) => {
                if msg.src().is_some_and(|src| src == &self.playbin) {
                    self.handle_async_done();
                }
            }
            gst::MessageView::StateChanged(sc) => {
                if sc.src().is_some_and(|s| s == &self.playbin) {
                    #[cfg(feature = "profiling-logs")]
                    self.log_playbin_state_change(sc.old(), sc.current(), sc.pending());
                    if sc.current() == gst::State::Playing {
                        self.playing_state_requested_at = None;
                    }
                    // Whether the position advances follows the pipeline's
                    // state; a seek reports its own position once it lands.
                    let mut changed = self.snapshot.state != PlaybackState::Stopped
                        && !self.seek_pending()
                        && self.sample_pipeline_position();
                    // The bridge polls only while playback plays, so what a
                    // run that prerolls paused has learned, its duration
                    // and its channels, is read here.
                    if self.snapshot.state != PlaybackState::Stopped
                        || self.snapshot.duration == Duration::ZERO
                    {
                        changed |= self.refresh_duration();
                    }
                    changed |= self.follow_output_mix();
                    changed |= self.follow_replay_gain();
                    if changed {
                        self.emit_snapshot();
                    }
                }
            }
            _ => {}
        }
    }

    fn handle_error_message(&mut self, err: &gst::message::Error) {
        eprintln!(
            "[ferrous] gstreamer error from {:?}: {} ({:?})",
            err.src().map(gstreamer::prelude::GstObjectExt::path_string),
            err.error(),
            err.debug()
        );
        let error = err.error();
        // Removal can race the provider notification or opening a stream.
        // Fall back once for this target. Never skip a track for it, or
        // interpret an input/decoder failure as a lost output.
        if let Some(target) = &self.routing.target {
            if self
                .output_sink
                .as_ref()
                .is_some_and(|sink| err.src() == Some(sink.upcast_ref()))
            {
                let remaining = self
                    .routing
                    .devices
                    .iter()
                    .filter(|d| d.id != *target)
                    .cloned()
                    .collect();
                // Advertise the fallback without erasing the provider's
                // list. Selecting the unavailable row again can reopen a
                // still-connected device after a transient sink failure.
                self.routing.target = None;
                let _ = self.event_tx.send(PlaybackEvent::AudioDevices(remaining));
                self.reopen_output(self.routing.preference.pause_on_disconnect);
                return;
            }
        }
        let file = input_file(err.src());
        let not_found = error.matches(gst::ResourceError::NotFound);
        let (file, detail) = match self.missing_plugin.take() {
            Some(missing)
                if error.matches(gst::CoreError::MissingPlugin)
                    || error.matches(gst::StreamError::CodecNotFound) =>
            {
                (
                    file.or(missing.file),
                    missing_plugin_detail(&missing.description),
                )
            }
            _ => (file, error.to_string()),
        };
        // Every later message of the faulted run is discarded.
        self.fail_track(file, detail, not_found);
    }

    /// A `parsebin` of the run holds the stream of `file` after exposing it,
    /// so the run never plays it (see `parsebin_stall`): the current track
    /// does not start, or the successor that the pipeline was handed does
    /// not follow it. Start the run again where the current track is,
    /// which hands the successor over again. The same file stalling again
    /// before failures are forgotten fails it.
    fn handle_stalled_stream(&mut self, file: Option<PathBuf>) {
        // An unknown input is the committed track's.
        let file = file.or_else(|| self.snapshot.current.clone());
        let name = file
            .as_deref()
            .and_then(Path::file_name)
            .map_or_else(|| "?".into(), |name| name.to_string_lossy());
        if file.is_some() && self.stalled_file == file {
            eprintln!("[ferrous] GStreamer stalled again while starting {name}");
            self.stalled_file = None;
            self.fail_track(file, STALLED_STREAM_DETAIL.to_owned(), false);
            return;
        }
        eprintln!("[ferrous] GStreamer stalled while starting {name}; starting the run again");
        self.stalled_file = file;
        // Also a run that prerolls for a restart, which then never does.
        self.restart = Some(RunRestart::Required);
        self.restart_at_current_position();
    }

    /// Remember a missing plugin, to name it in the error that follows.
    fn note_missing_plugin(&mut self, missing: &gst_pbutils::MissingPluginMessage<'_>) {
        let description = missing.description().to_string();
        eprintln!("[ferrous] missing GStreamer plugin: {description}");
        // The first report names the input; later ones repeat it.
        if self.missing_plugin.is_none() {
            self.missing_plugin = Some(MissingPlugin {
                file: input_file(missing.msg.src()),
                description,
            });
        }
    }

    /// Silence the pipeline before it is stopped or restarted. The samples
    /// it has queued are dropped with the run, so a stepped fade would only
    /// delay the switch. The output stays silent until the next run plays;
    /// see `OutputRise::Silenced`.
    fn mute(&mut self) {
        self.applied_volume = 0.0;
        self.output_rise = OutputRise::Silenced;
        self.volume_ramp_tick_at = None;
        self.write_applied_volume();
    }

    fn switch_track(&mut self, path: &Path, uri: &str, force_play: bool) {
        let was_playing = self.snapshot.state == PlaybackState::Playing || force_play;
        self.mute();
        self.playing_state_requested_at = None;
        let _ = self.set_pipeline_state(gst::State::Null);
        let _ = self.set_pipeline_state(gst::State::Ready);
        // Also drops a successor staged while the old run was stopping.
        self.begin_pipeline_run(false);
        self.snapshot.current = Some(path.to_path_buf());
        self.set_run_uri(path, uri);
        self.snapshot.current_file = FileStamp::of(path);
        self.snapshot.recording = None;
        if was_playing {
            // The new run plays from the track's start.
            self.begin_track_start();
            let _ = self.set_pipeline_state(gst::State::Playing);
            self.playing_state_requested_at = Some(Instant::now());
            self.snapshot.state = PlaybackState::Playing;
            // Re-assert the volume after the state change, so that elements
            // the new run created also have it.
            self.write_applied_volume();
        } else if self.snapshot.state == PlaybackState::Paused {
            let _ = self.set_pipeline_state(gst::State::Paused);
            self.end_startup_fade();
            self.startup_ramp_hold_left = None;
        } else {
            self.end_startup_fade();
            self.startup_ramp_hold_left = None;
        }
        // The new run starts at the beginning and advances once it plays.
        self.set_position_sample(Duration::ZERO, false);
        self.snapshot.duration = Duration::ZERO;
        self.snapshot.current_bitrate_kbps = None;
        self.clear_recent_seek_trace();
    }
}

/// Create the pipeline and the runtime that drives it.
fn start_gst_engine(
    event_tx: Sender<PlaybackEvent>,
    analysis_tx: Sender<AnalysisCommand>,
    build_output: impl FnOnce() -> anyhow::Result<Output>,
) -> anyhow::Result<(GstPlaybackRuntime, gst::Bus)> {
    gst::init().context("GStreamer could not be initialized")?;
    configure_raw_surround_decoding();

    let playbin = gst::ElementFactory::make("playbin3").build().map_err(|_| {
        anyhow!("GStreamer's playbin3 element is missing; install the GStreamer base plugins")
    })?;
    configure_playbin_flags(&playbin);
    // The engine discards the messages of a run that ended itself, counting
    // them; see `BusCount`.
    playbin.set_property("auto-flush-bus", false);

    let output_mix = Arc::new(OutputMix::default());
    let gain_stage = GainStage::new();

    let (output, monitor) = build_output()?;
    let output_segments = OutputSegments::observe(&output);
    let analysis_sink =
        build_audio_output_bin(analysis_tx.clone(), &output_mix, &gain_stage, &output)?;
    playbin.set_property("audio-sink", &analysis_sink);

    // Strip leading partial-frame data and trailing APEv2 tags from raw
    // surround file sources so the AC3/DTS parser only receives clean,
    // sync-aligned audio.  Without this, the parser must scan for sync
    // words through garbage data, causing gaps during gapless transitions.
    install_raw_surround_source_probe(&playbin);
    // That stripped tag holds the gains of a raw AC3/DTS file, and
    // `wavparse` skips a WAV file's: send them with the stream.
    super::source_gain_tags::connect(&playbin);
    prepare_and_report_ac3_frames(&playbin);
    // Accurate seeks in a raw AC3 file read from the second before their
    // target rather than from the last frame played.
    index_raw_ac3_frames(&playbin);

    let stream_durations = Arc::new(Mutex::new(StreamDurations::default()));
    let stream_ends = Arc::new(Mutex::new(StreamEndHold::default()));
    install_stream_probes(&playbin, &stream_durations, &stream_ends);

    let queue_state = Arc::new(Mutex::new(GaplessQueue::new()));

    let bus = playbin.bus().context("playbin has no bus")?;
    let mut runtime = GstPlaybackRuntime::new(
        playbin,
        queue_state,
        analysis_tx,
        event_tx,
        output_mix,
        stream_durations,
        stream_ends,
    );
    if !cfg!(test) {
        runtime.scrub_sink = output
            .factory()
            .context("missing output factory")?
            .name()
            .to_string();
    }
    if let Some(monitor) = monitor {
        runtime.output_sink = Some(output);
        runtime.route_output(AudioOutput::default(), monitor.devices());
        runtime.monitor = Some(monitor);
    }
    runtime.output_segments = output_segments;
    runtime.gain_stage = gain_stage;
    runtime.input_switches.connect(&runtime.playbin);
    runtime
        .stream_volume
        .watch_output(analysis_sink.upcast_ref());
    connect_about_to_finish(&runtime);
    runtime.write_applied_volume();
    Ok((runtime, bus))
}

/// Stage the successor whenever the pipeline of `runtime` asks for one.
fn connect_about_to_finish(runtime: &GstPlaybackRuntime) {
    let queue_state = Arc::clone(&runtime.queue_state);
    let stream_durations = Arc::clone(&runtime.stream_durations);
    let analysis_tx = runtime.analysis_tx.clone();
    let input_switches = Arc::clone(&runtime.input_switches);
    let source_activation = Arc::clone(&runtime.source_activation);
    let gain_stage = Arc::clone(&runtime.gain_stage);
    #[cfg(test)]
    let calls = Arc::clone(&runtime.about_to_finish);
    // Runs on a streaming thread once the pipeline has read all of the
    // last stream it was given, usually about 2 s before that stream ends
    // and at once for a short file.
    runtime
        .playbin
        .connect("about-to-finish", false, move |values| {
            #[cfg(test)]
            calls.emitted.fetch_add(1, Ordering::SeqCst);
            if let Some(playbin) = values
                .first()
                .and_then(|value| value.get::<gst::Element>().ok())
            {
                // Not while the run ends, which drops the successor anyway.
                let handed_over = input_switches.hand_over(|| {
                    stage_successor(
                        &queue_state,
                        &stream_durations,
                        &analysis_tx,
                        &gain_stage,
                        |uri| {
                            // Activates the successor's source.
                            source_activation.hand_over(|| playbin.set_property("uri", uri));
                        },
                    )
                });
                if let Some(stream) = handed_over.flatten() {
                    record_opened(&stream);
                }
            }
            #[cfg(test)]
            calls.returned.fetch_add(1, Ordering::SeqCst);
            None
        });
}

/// How often the pipeline emitted about-to-finish and how often the
/// engine's handler returned, for the reports of engine tests.
#[cfg(test)]
#[derive(Debug, Default)]
struct AboutToFinishCalls {
    emitted: AtomicU64,
    returned: AtomicU64,
}

/// Run the engine until its commands end. Returns what it left behind.
fn run_gst_engine(
    mut runtime: GstPlaybackRuntime,
    bus: &gst::Bus,
    cmd_rx: &Receiver<PlaybackCommand>,
) -> EngineExit {
    // Wake for bus messages, such as the async-done that tells where a seek
    // landed or the end of a stream, and for files that become pending
    // release, instead of finding them at the next timeout: paused or
    // stopped, there is none.
    let (wake_tx, wake_rx) = bounded::<()>(1);
    let located_rx = runtime.located_rx.clone();
    let outputs = runtime
        .monitor
        .as_ref()
        .map_or_else(crossbeam_channel::never, |monitor| monitor.changed.clone());
    let stream_volume_rx = runtime.stream_volume_rx.clone();
    runtime.releases.wake_with(wake_tx.clone());
    // Nothing posts on the bus of the stopped pipeline meanwhile, so every
    // message from here on is counted.
    runtime.drain_bus(bus);
    let posted = Arc::new(AtomicU64::new(0));
    runtime.bus_count = Some(BusCount {
        posted: Arc::clone(&posted),
        taken: 0,
    });
    bus.set_sync_handler(move |_, _| {
        posted.fetch_add(1, Ordering::Release);
        let _ = wake_tx.try_send(());
        gst::BusSyncReply::Pass
    });
    loop {
        #[cfg(test)]
        runtime.wakes.fetch_add(1, Ordering::Relaxed);
        let timer = runtime
            .command_wait_timeout(Instant::now())
            .map_or_else(crossbeam_channel::never, crossbeam_channel::after);
        let updates = runtime
            .scrub
            .as_ref()
            .map_or_else(crossbeam_channel::never, |s| s.updated.clone());
        crossbeam_channel::select! {
            recv(updates) -> _ => runtime.scrub_updated(),
            recv(cmd_rx) -> cmd => {
                let Ok(cmd) = cmd else {
                    break;
                };
                // Commands that queued up while the engine was busy are
                // handled as one burst.
                let burst: Vec<_> = std::iter::once(cmd).chain(cmd_rx.try_iter()).collect();
                for step in merge_burst(burst) {
                    // Act on the pipeline's latest state, such as a successor
                    // that has just started.
                    runtime.drain_bus(bus);
                    runtime.apply_step(step);
                }
            }
            recv(wake_rx) -> _ => {}
            recv(outputs) -> _ => {
                runtime.drain_bus(bus);
                if let Some(monitor) = &runtime.monitor {
                    runtime.route_output(runtime.routing.preference.clone(), monitor.devices());
                }
            }
            recv(located_rx) -> located => {
                if let Ok(located) = located {
                    runtime.drain_bus(bus);
                    runtime.handle_located(located);
                }
            }
            recv(stream_volume_rx) -> report => {
                if let Ok(report) = report {
                    runtime.drain_bus(bus);
                    runtime.handle_stream_volume(report);
                    runtime.handle_stream_volume_reports();
                }
            }
            recv(timer) -> _ => {}
        }
        runtime.drain_bus(bus);
        // Paused, as for a cue, the bridge does not poll, so a run that
        // never prerolls is caught here.
        runtime.check_stuck_state_change();
        let now = Instant::now();
        runtime.poll_volume_ramp(now);
        runtime.report_unreleased(now);
        if let Some(session) = &runtime.scrub {
            let mut controls = session.controls.lock();
            *controls = runtime.scrub_controls(controls.rate);
        }
    }

    bus.unset_sync_handler();
    runtime.bus_count = None;
    let _ = runtime.set_pipeline_state(gst::State::Null);
    // The pipeline does not flush its bus itself (see `start_gst_engine`),
    // and a message on it holds its source, such as the pipeline, which
    // holds the bus: without this, the pipeline would never be freed.
    bus.set_flushing(true);
    EngineExit {
        unreleased: runtime
            .releases
            .wait_released(Instant::now() + EXIT_RELEASE_WAIT),
    }
}

/// A step of the engine: a command, or a burst of commands merged into one.
#[derive(Debug)]
enum EngineStep {
    Command(PlaybackCommand),
    /// `requests` Seek commands in a row, of which only the last one, to
    /// `position`, is carried out.
    Seek {
        position: Duration,
        requests: u64,
    },
    /// Next (`true`) and Previous presses in a row.
    Navigate(Vec<bool>),
}

/// Merge a burst of commands: seeks in a row become one seek to the last
/// target, and Next and Previous presses in a row become one move by all of
/// them, which starts only the track it ends on. The bridge's polls are
/// answered once, after the burst.
fn merge_burst(commands: Vec<PlaybackCommand>) -> Vec<EngineStep> {
    let mut steps: Vec<EngineStep> = Vec::new();
    let mut poll = false;
    for command in commands {
        match (command, steps.last_mut()) {
            (PlaybackCommand::Poll, _) => poll = true,
            (PlaybackCommand::Seek(target), Some(EngineStep::Seek { position, requests })) => {
                *position = target;
                *requests += 1;
            }
            (PlaybackCommand::Seek(position), _) => steps.push(EngineStep::Seek {
                position,
                requests: 1,
            }),
            (command @ (PlaybackCommand::Next | PlaybackCommand::Previous), last) => {
                let next = matches!(command, PlaybackCommand::Next);
                if let Some(EngineStep::Navigate(moves)) = last {
                    moves.push(next);
                } else {
                    steps.push(EngineStep::Navigate(vec![next]));
                }
            }
            (command, _) => steps.push(EngineStep::Command(command)),
        }
    }
    if poll {
        steps.push(EngineStep::Command(PlaybackCommand::Poll));
    }
    steps
}

/// Stage the natural successor when the pipeline asks for one, and give
/// a gapless successor to the pipeline with `hand_over`, which receives
/// its URI. Only stage it here; the runtime commits it when its stream
/// starts or at end of stream.
///
/// The URI is handed over under the queue lock, so a rename reaches the
/// queue either before the successor is staged or after the pipeline was
/// given its URI and opened the file. Returns the stream of a successor
/// given to the pipeline, for the caller to record with `record_opened`.
/// Do not call into playbin here otherwise: a query can deadlock with a
/// state change on the engine thread.
fn stage_successor(
    queue_state: &Mutex<GaplessQueue>,
    stream_durations: &Mutex<StreamDurations>,
    analysis_tx: &Sender<AnalysisCommand>,
    gain_stage: &GainStage,
    hand_over: impl FnOnce(&str),
) -> Option<OpenedStream> {
    let mut queue = match queue_state.lock() {
        Ok(queue) => queue,
        Err(e) => {
            eprintln!("[ferrous] about-to-finish: queue lock poisoned: {e}");
            return None;
        }
    };
    // Same file extension → gapless (same decoder reused).
    // Different extension → let EOS fire, handle in bus handler.
    let staged = queue.stage_natural(|finishing, next| {
        if same_audio_extension(finishing, next) && file_uri(next).is_some() {
            Handoff::Gapless
        } else {
            Handoff::AtEos
        }
    })?;
    if staged.staged_spectrogram {
        // Send while holding the queue lock so that a cancellation cannot
        // reach analysis before this request. The staging thread checks
        // format compatibility itself.
        let _ = analysis_tx.send(AnalysisCommand::PrepareGaplessContinuation {
            path: staged.path.clone(),
        });
    }
    if staged.handoff != Handoff::Gapless {
        return None;
    }
    let mut uri = file_uri(&staged.path)?;
    if crate::video::is_video(&staged.path) {
        uri = super::video_source::uri(&uri, queue.feeding_audio_track());
    }
    let mogg = crate::mogg::is_mogg(&staged.path);
    let stream = stream_durations
        .lock()
        .ok()
        .map(|mut durations| durations.hand_over(staged.path));
    // Before the successor's stream can reach the output.
    gain_stage.hand_over(staged.pick, staged.repeats_current, mogg);
    // Opens the file; see `OpenedStream`.
    hand_over(&uri);
    stream
}

/// Record what the source of `stream` found at its file right after it
/// opened it; see `OpenedStream`. This reads the file system, which can
/// block, so call it outside the queue lock and outside a handover, which
/// playback commands and the end of a run wait for.
fn record_opened(stream: &OpenedStream) {
    let since = file_identity::since_now();
    let found = file_identity::FileVersion::read(&stream.file)
        .map(|found| WatchedFile::new(ResolvedPath::of(&stream.file), found, since));
    let _ = stream.recording.watch.set(found);
}

/// Engine wake-up interval while a fade or silence hold is running.
const VOLUME_RAMP_TICK: Duration = Duration::from_millis(5);
/// Time a volume change takes to cross the whole level scale.
const VOLUME_FADE_FULL_SCALE: Duration = Duration::from_millis(220);
/// Time the fade-in from silence of a start takes to reach full level.
const STARTUP_FADE_FULL_SCALE: Duration = Duration::from_millis(90);
/// Silence held at the start of an AC3/DTS track before its fade-in.
const RAW_SURROUND_START_HOLD: Duration = Duration::from_millis(80);

/// Remaining level distance that counts as arrived; it absorbs rounding from
/// stepping in small increments (about 0.003 dB at full level).
const VOLUME_LEVEL_SNAP: f32 = 1e-4;

/// Move `level` toward `target` by the distance a full-scale fade covers in
/// `elapsed`.  Returns `None` once the target is reached.
fn step_volume_level(
    level: f32,
    target: f32,
    elapsed: Duration,
    full_scale: Duration,
) -> Option<f32> {
    let max_step = elapsed.as_secs_f32() / full_scale.as_secs_f32();
    let delta = target - level;
    (delta.abs() > max_step + VOLUME_LEVEL_SNAP).then(|| level + delta.signum() * max_step)
}

/// The streams of the pipeline run that are still needed, in play order:
/// the audible track's stream, then each successor handed to the pipeline,
/// with the duration its parser last reported. A stream is identified by
/// its place in this list. Its file, the path the pipeline was given, only
/// matches parser reports and errors to it and does not change when the
/// track is renamed.
#[derive(Debug, Default)]
struct StreamDurations {
    streams: VecDeque<RunStream>,
    /// Serial number of the next stream.
    next_serial: u64,
}

#[derive(Debug)]
struct RunStream {
    serial: u64,
    file: PathBuf,
    duration: Option<Duration>,
    /// None until the run starts. A successor opens at handover.
    opened: Option<Recording>,
}

/// The source opens the file during the state change that starts the run
/// or during the handover of a successor. Record what it found just after
/// the open, outside the queue lock. Only this stream and its snapshots
/// share the result, even if a different stream has since taken its place.
#[derive(Debug)]
struct OpenedStream {
    file: PathBuf,
    recording: Recording,
}

impl RunStream {
    fn open(&mut self) -> OpenedStream {
        let recording = Recording::default();
        self.opened = Some(recording.clone());
        OpenedStream {
            file: self.file.clone(),
            recording,
        }
    }
}

impl StreamDurations {
    /// Start a run with the stream of `file`.
    fn start_run(&mut self, file: PathBuf) {
        self.clear();
        self.push(file);
    }

    /// The pipeline was given a successor that reads `file`, and its source
    /// opens it.
    fn hand_over(&mut self, file: PathBuf) -> OpenedStream {
        self.push(file).open()
    }

    fn push(&mut self, file: PathBuf) -> &mut RunStream {
        let serial = self.next_serial;
        self.next_serial += 1;
        self.streams.push_back(RunStream {
            serial,
            file,
            duration: None,
            opened: None,
        });
        self.streams.back_mut().expect("just pushed")
    }

    /// The run's first stream, when the run was started just now. A
    /// successor is opened by its handover instead.
    fn run_opened(&mut self) -> Option<OpenedStream> {
        self.streams
            .front_mut()
            .filter(|stream| stream.opened.is_none())
            .map(RunStream::open)
    }

    /// What the source of each opened stream found, by place in play order,
    /// as the app's saves replaced it since. What a source found is not
    /// known while it is read, and counts as nothing: the track is given to
    /// the pipeline again if its new path names a file, as when a rename
    /// races the open.
    fn opened_files(&self) -> Vec<(usize, u64, Option<FileId>)> {
        self.streams
            .iter()
            .enumerate()
            .filter_map(|(position, stream)| {
                let found = stream.opened.as_ref()?.version().map(|version| version.id);
                Some((position, stream.serial, found))
            })
            .collect()
    }

    /// The file that the stream `serial` opened was renamed to `path`.
    fn renamed(&self, serial: u64, path: ResolvedPath) {
        if let Some(Some(watched)) = self
            .streams
            .iter()
            .find(|stream| stream.serial == serial)
            .and_then(|stream| stream.opened.as_ref()?.watch.get())
        {
            watched.renamed(path);
        }
    }

    /// The oldest successor became audible.
    fn commit(&mut self) {
        self.streams.pop_front();
    }

    /// Record what the parser of a stream reading `file` reports. A file
    /// queued twice has one duration, so every stream reading it takes the
    /// report.
    fn record(&mut self, file: &Path, duration: Duration) {
        for stream in self.streams.iter_mut().filter(|stream| stream.file == file) {
            stream.duration = Some(duration);
        }
    }

    /// Place in play order of the first stream reading `file`: 0 for the
    /// audible stream, then the successors handed to the pipeline.
    fn position(&self, file: &Path) -> Option<usize> {
        self.streams.iter().position(|stream| stream.file == file)
    }

    /// Duration of the audible stream.
    fn current(&self) -> Option<Duration> {
        self.streams.front()?.duration
    }

    fn clear(&mut self) {
        self.streams.clear();
    }
}

/// Orders the state changes that end a pipeline run, to Ready or Null,
/// against what uridecodebin3 does at a gapless switch under its state lock
/// on streaming threads: it activates the successor's source when
/// about-to-finish hands it over, and it switches its input to the
/// successor once the input has drained.
///
/// A run ends with uridecodebin3 going from Paused to Ready. Holding its
/// state lock, it marks itself as shutting down, which wakes a successor
/// that waits for the input to drain, and then deactivates the outputs of
/// its sources, which waits for their streaming threads. A streaming thread
/// that meanwhile hands over a successor waits for that state lock, and so
/// does one that brings a successor's first buffer to uridecodebin3 once
/// the input has drained (`uri_src_block_probe` switches the input, and
/// `free_source_handler` takes the lock). One that brings it before the
/// input has drained waits for the drain, which the shutdown no longer
/// announces. Each holds a lock that the state change goes on to wait for,
/// the play items lock or a stream lock, so the engine thread and the
/// streaming thread deadlock. The code involved is the same in `GStreamer`
/// 1.24 and 1.28; see `GStreamer` issues 3490, 4137, 4310, and 4644.
///
/// So the end of a run waits for a handover or a switch in progress, and
/// neither starts until the run has ended:
///
/// - about-to-finish hands over a successor only while the run does not
///   end, as the end drops the successor anyway;
/// - the first data of a successor's source is held at the source's output,
///   in a block that the deactivation of the output flushes, until the input
///   has drained and the run does not end. uridecodebin3 then switches to the
///   successor at once, and the switch ends when the data has passed it.
///
/// The changes of state between Paused and Playing take neither the play
/// items lock of uridecodebin3 nor stream locks, so a switch only waits for
/// them; they are not ordered.
#[derive(Default)]
pub(crate) struct InputSwitches {
    state: Mutex<InputSwitchState>,
    /// Signalled when a handover or a switch has finished.
    settled: Condvar,
}

#[derive(Default)]
struct InputSwitchState {
    /// The engine ends the run: it changes the pipeline's state to Ready or
    /// Null.
    ending: bool,
    /// About-to-finish callbacks that hand over a successor.
    handovers: usize,
    /// The sources of the run, the `urisourcebin` of each input, in the
    /// order of their activation.
    sources: Vec<RunSource>,
    /// Ends of runs that wait for a handover or a switch to finish.
    #[cfg(test)]
    ends_waiting: usize,
}

struct RunSource {
    bin: gst::glib::WeakRef<gst::Element>,
    phase: SourcePhase,
    outputs: Vec<SourceOutput>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SourcePhase {
    /// uridecodebin3 has not taken data from the source yet. Its first data
    /// waits at its outputs.
    Waiting,
    /// The first data was let through to uridecodebin3, which switches its
    /// input to the source unless it is the input already.
    Switching,
    /// uridecodebin3 takes the data of the source: it is the input, or was.
    Input,
}

struct SourceOutput {
    /// The source's output pad, a ghost pad.
    pad: gst::glib::WeakRef<gst::Pad>,
    /// End of stream has passed uridecodebin3 at this output.
    drained: bool,
    /// The block of the output's first data, on the internal pad of the
    /// output, until the source may be switched to.
    hold: Option<(gst::glib::WeakRef<gst::Pad>, gst::PadProbeId)>,
    /// The first data waits in the block.
    held: bool,
}

/// Blocks to remove, outside the lock of `InputSwitches`.
type Holds = Vec<(gst::glib::WeakRef<gst::Pad>, gst::PadProbeId)>;

fn remove_holds(holds: Holds) {
    for (pad, probe) in holds {
        if let Some(pad) = pad.upgrade() {
            pad.remove_probe(probe);
        }
    }
}

impl InputSwitchState {
    fn source_of(&mut self, output: &gst::Pad) -> Option<&mut RunSource> {
        self.sources.iter_mut().find(|source| {
            source
                .outputs
                .iter()
                .any(|known| known.pad.upgrade().as_ref() == Some(output))
        })
    }

    fn output(&mut self, pad: &gst::Pad) -> Option<&mut SourceOutput> {
        self.sources
            .iter_mut()
            .flat_map(|source| source.outputs.iter_mut())
            .find(|known| known.pad.upgrade().as_ref() == Some(pad))
    }

    /// Whether uridecodebin3 may switch its input to a waiting source now:
    /// the run does not end, no switch is in progress, and the input has
    /// drained, so that the switch happens at once.
    fn may_switch(&self) -> bool {
        !self.ending
            && self
                .sources
                .iter()
                .all(|source| source.phase != SourcePhase::Switching)
            && self
                .sources
                .iter()
                .filter(|source| source.phase == SourcePhase::Input)
                .flat_map(|source| source.outputs.iter())
                .filter(|output| output.pad.upgrade().is_some())
                .all(|output| output.drained)
    }

    /// Let the first waiting source whose data waits be switched to, if it
    /// may be. Returns the blocks to remove.
    fn release_next(&mut self) -> Holds {
        if !self.may_switch() {
            return Vec::new();
        }
        let Some(source) = self.sources.iter_mut().find(|source| {
            source.phase == SourcePhase::Waiting && source.outputs.iter().any(|output| output.held)
        }) else {
            return Vec::new();
        };
        source.phase = SourcePhase::Switching;
        source.take_holds()
    }
}

impl RunSource {
    fn take_holds(&mut self) -> Holds {
        self.outputs
            .iter_mut()
            .filter_map(|output| {
                output.held = false;
                output.hold.take()
            })
            .collect()
    }
}

impl InputSwitches {
    fn lock(&self) -> MutexGuard<'_, InputSwitchState> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// Run `end`, which changes the pipeline's state to Ready or Null, once
    /// no handover or switch is in progress, and keep new ones from starting
    /// until it has returned. Both take moments: a switch is let through
    /// only once the input has drained, so uridecodebin3 does not wait for
    /// the input.
    pub(crate) fn end_run<R>(&self, end: impl FnOnce() -> R) -> R {
        let mut state = self.lock();
        state.ending = true;
        #[cfg(test)]
        {
            state.ends_waiting += 1;
        }
        while state.handovers > 0
            || state
                .sources
                .iter()
                .any(|source| source.phase == SourcePhase::Switching)
        {
            state = self
                .settled
                .wait(state)
                .unwrap_or_else(PoisonError::into_inner);
        }
        #[cfg(test)]
        {
            state.ends_waiting -= 1;
        }
        drop(state);
        let result = end();
        let holds = {
            let mut state = self.lock();
            state.ending = false;
            // The sources removed their outputs, which flushed the data that
            // waited. A source that the next run reuses adds new ones.
            state
                .sources
                .drain(..)
                .flat_map(|mut source| source.take_holds())
                .collect()
        };
        remove_holds(holds);
        result
    }

    /// Run `hand_over`, which hands a successor to the pipeline, unless the
    /// run ends. Returns what it returned, if it ran.
    pub(crate) fn hand_over<T>(&self, hand_over: impl FnOnce() -> T) -> Option<T> {
        {
            let mut state = self.lock();
            if state.ending {
                return None;
            }
            state.handovers += 1;
        }
        let result = hand_over();
        self.lock().handovers -= 1;
        self.settled.notify_all();
        Some(result)
    }

    /// Whether the end of a run waits for a handover in progress.
    #[cfg(test)]
    fn run_end_waits_for_handover(&self) -> bool {
        let state = self.lock();
        state.ends_waiting > 0 && state.handovers > 0
    }

    /// Watch the outputs of every source that uridecodebin3 in `playbin`
    /// adds.
    pub(crate) fn connect(self: &Arc<Self>, playbin: &gst::Element) {
        let switches = Arc::clone(self);
        playbin.connect("deep-element-added", false, move |values| {
            let element = values.get(2)?.get::<gst::Element>().ok()?;
            if element
                .factory()
                .is_some_and(|factory| factory.name() == "urisourcebin")
            {
                let switches = Arc::clone(&switches);
                // Connected after uridecodebin3's own handler, which blocks
                // the outputs of a successor in a probe, so the probes added
                // here on the same pad come after uridecodebin3's.
                element.connect_pad_added(move |bin, pad| switches.watch_output(bin, pad));
            }
            None
        });
    }

    fn watch_output(self: &Arc<Self>, bin: &gst::Element, pad: &gst::Pad) {
        let Some(internal) = pad
            .downcast_ref::<gst::GhostPad>()
            .and_then(gst::prelude::ProxyPadExt::internal)
        else {
            return;
        };
        if pad.direction() != gst::PadDirection::Src {
            return;
        }
        let mut state = self.lock();
        let known = state
            .sources
            .iter()
            .position(|source| source.bin.upgrade().as_ref() == Some(bin));
        let index = known.unwrap_or_else(|| {
            state.sources.push(RunSource {
                bin: bin.downgrade(),
                phase: SourcePhase::Waiting,
                outputs: Vec::new(),
            });
            state.sources.len() - 1
        });
        let switches = Arc::clone(self);
        let output = pad.downgrade();
        // Added under the lock, so the block is known before data arrives.
        let hold = internal.add_probe(
            gst::PadProbeType::BLOCK
                | gst::PadProbeType::BUFFER
                | gst::PadProbeType::BUFFER_LIST
                | gst::PadProbeType::EVENT_DOWNSTREAM,
            move |_, info| {
                if is_event_but_gap(info) {
                    return gst::PadProbeReturn::Pass;
                }
                output
                    .upgrade()
                    .map_or(gst::PadProbeReturn::Remove, |output| {
                        switches.first_data(&output)
                    })
            },
        );
        state.sources[index].outputs.push(SourceOutput {
            pad: pad.downgrade(),
            drained: false,
            hold: hold.map(|probe| (internal.upcast_ref::<gst::Pad>().downgrade(), probe)),
            held: false,
        });
        drop(state);

        let switches = Arc::clone(self);
        let output = pad.downgrade();
        internal.add_probe(
            gst::PadProbeType::EVENT_DOWNSTREAM,
            move |internal, info| {
                if let (Some(output), Some(gst::PadProbeData::Event(event))) =
                    (output.upgrade(), &info.data)
                {
                    switches.watch_drain(internal.upcast_ref(), &output, event);
                }
                gst::PadProbeReturn::Ok
            },
        );

        // Runs after uridecodebin3's block of a successor's output, so the
        // first data that passes it has passed the switch.
        let switches = Arc::clone(self);
        pad.add_probe(
            gst::PadProbeType::BUFFER
                | gst::PadProbeType::BUFFER_LIST
                | gst::PadProbeType::EVENT_DOWNSTREAM,
            move |output, info| {
                if is_event_but_gap(info) {
                    return gst::PadProbeReturn::Ok;
                }
                switches.switched(output);
                gst::PadProbeReturn::Remove
            },
        );
    }

    /// The first data of `output` arrived at its internal pad, before
    /// uridecodebin3. Let it through if its source may take part in the
    /// input, and hold it otherwise.
    fn first_data(&self, output: &gst::Pad) -> gst::PadProbeReturn {
        let mut state = self.lock();
        let may_switch = state.may_switch();
        let Some(source) = state.source_of(output) else {
            // A source of a run that has ended.
            return gst::PadProbeReturn::Remove;
        };
        let holds = match source.phase {
            SourcePhase::Input | SourcePhase::Switching => Vec::new(),
            SourcePhase::Waiting if may_switch => {
                source.phase = SourcePhase::Switching;
                source.take_holds()
            }
            SourcePhase::Waiting => {
                if let Some(own) = state.output(output) {
                    own.held = true;
                }
                return gst::PadProbeReturn::Ok;
            }
        };
        if let Some(own) = state.output(output) {
            own.hold = None;
        }
        drop(state);
        // The other outputs of the source; this one's block goes with the
        // returned value.
        let own = output
            .downcast_ref::<gst::GhostPad>()
            .and_then(gst::prelude::ProxyPadExt::internal)
            .map(Cast::upcast::<gst::Pad>);
        remove_holds(
            holds
                .into_iter()
                .filter(|(pad, _)| pad.upgrade() != own)
                .collect(),
        );
        gst::PadProbeReturn::Remove
    }

    /// Data of `output` passed uridecodebin3, which has switched its input
    /// to the output's source if it was not the input yet.
    fn switched(&self, output: &gst::Pad) {
        let mut state = self.lock();
        if let Some(source) = state.source_of(output) {
            source.phase = SourcePhase::Input;
        }
        drop(state);
        self.settled.notify_all();
    }

    /// Track whether `output` has drained, from the `event` at its
    /// `internal` pad.
    fn watch_drain(self: &Arc<Self>, internal: &gst::Pad, output: &gst::Pad, event: &gst::Event) {
        match event.type_() {
            gst::EventType::Eos => {
                let switches = Arc::clone(self);
                let output = output.downgrade();
                let drained = move || {
                    if let Some(output) = output.upgrade() {
                        switches.drained(&output);
                    }
                };
                // The end of stream drains the input once uridecodebin3 has
                // taken it, which is when the push that brings it returns.
                match internal.peer() {
                    Some(peer) => {
                        peer.add_probe(gst::PadProbeType::IDLE, move |_, _| {
                            drained();
                            gst::PadProbeReturn::Remove
                        });
                    }
                    None => drained(),
                }
            }
            gst::EventType::StreamStart | gst::EventType::Segment => {
                if let Some(output) = self.lock().output(output) {
                    output.drained = false;
                }
            }
            _ => {}
        }
    }

    fn drained(&self, output: &gst::Pad) {
        let holds = {
            let mut state = self.lock();
            if let Some(output) = state.output(output) {
                output.drained = true;
            }
            state.release_next()
        };
        remove_holds(holds);
    }
}

/// Whether the probe `info` carries an event other than a gap, which
/// uridecodebin3 lets through to a successor that it has not switched to.
fn is_event_but_gap(info: &gst::PadProbeInfo) -> bool {
    matches!(
        &info.data,
        Some(gst::PadProbeData::Event(event)) if event.type_() != gst::EventType::Gap
    )
}

/// While a seek is prepared, holds back the end of every stream that the
/// pipeline parses, so the pipeline asks for a successor only after the
/// seek. playbin3 asks for the successor of a stream once, when it has read
/// the stream to its end; a short track is read to its end while a
/// restarted run prerolls, before its seek. Without the hold, its successor
/// could then only start after end of stream, with a gap.
#[derive(Default)]
struct StreamEndHold {
    held: bool,
    /// Source pads of the parsers, which carry the parsed streams.
    pads: Vec<gst::glib::WeakRef<gst::Pad>>,
    /// The blocking probes of a hold.
    blocks: Vec<(gst::glib::WeakRef<gst::Pad>, gst::PadProbeId)>,
}

impl StreamEndHold {
    /// A parser exposed `pad`. Hold its end too while a hold lasts.
    fn add_pad(&mut self, pad: &gst::Pad) {
        self.pads.retain(|pad| pad.upgrade().is_some());
        self.pads.push(pad.downgrade());
        if self.held {
            self.block(pad);
        }
    }

    fn hold(&mut self) {
        if std::mem::replace(&mut self.held, true) {
            return;
        }
        let pads: Vec<_> = self
            .pads
            .iter()
            .filter_map(gst::glib::WeakRef::upgrade)
            .collect();
        for pad in &pads {
            self.block(pad);
        }
    }

    fn release(&mut self) {
        self.held = false;
        for (pad, probe) in self.blocks.drain(..) {
            if let Some(pad) = pad.upgrade() {
                pad.remove_probe(probe);
            }
        }
    }

    /// Block `pad` at its end of stream. A flush, as from a seek, drops
    /// the held end; the stream ends again after the seek.
    fn block(&mut self, pad: &gst::Pad) {
        let probe = pad.add_probe(
            gst::PadProbeType::BLOCK | gst::PadProbeType::EVENT_DOWNSTREAM,
            |_, info| match info.data {
                Some(gst::PadProbeData::Event(ref event))
                    if event.type_() == gst::EventType::Eos =>
                {
                    gst::PadProbeReturn::Ok
                }
                _ => gst::PadProbeReturn::Pass,
            },
        );
        if let Some(probe) = probe {
            self.blocks.push((pad.downgrade(), probe));
        }
    }
}

/// Keep track of the FLAC parsers that `playbin` plugs, which the engine
/// adds located frames to.
fn track_flac_parsers(playbin: &gst::Element) -> Arc<Mutex<Vec<gst::glib::WeakRef<gst::Element>>>> {
    let parsers = Arc::new(Mutex::new(Vec::<gst::glib::WeakRef<gst::Element>>::new()));
    let tracked = Arc::clone(&parsers);
    playbin.connect("deep-element-added", false, move |values| {
        let element = values.get(2)?.get::<gst::Element>().ok()?;
        if element
            .factory()
            .is_some_and(|factory| factory.name() == "flacparse")
        {
            if let Ok(mut parsers) = tracked.lock() {
                parsers.retain(|parser| parser.upgrade().is_some());
                parsers.push(element.downgrade());
            }
        }
        None
    });
    parsers
}

/// Install the probes on the source pads of every parser of the pipeline:
/// they record each stream's duration and hold its end during a seek. See
/// `install_stream_duration_probe` and `StreamEndHold`. Lock order: the
/// probes take `durations` and `stream_ends` one at a time.
fn install_stream_probes(
    playbin: &gst::Element,
    durations: &Arc<Mutex<StreamDurations>>,
    stream_ends: &Arc<Mutex<StreamEndHold>>,
) {
    let durations = Arc::clone(durations);
    let stream_ends = Arc::clone(stream_ends);
    playbin.connect("deep-element-added", false, move |values| {
        let element = values.get(2)?.get::<gst::Element>().ok()?;
        if element
            .factory()
            .is_some_and(|factory| factory.name() == "parsebin")
        {
            let durations = Arc::clone(&durations);
            let stream_ends = Arc::clone(&stream_ends);
            element.connect_pad_added(move |_, pad| {
                if pad.direction() == gst::PadDirection::Src {
                    install_stream_duration_probe(pad, Arc::clone(&durations));
                    if let Ok(mut stream_ends) = stream_ends.lock() {
                        stream_ends.add_pad(pad);
                    }
                }
            });
        }
        None
    });
}

/// Record the duration of every parsed stream under its file, from the
/// streaming thread that parses it: when its first buffer leaves the
/// parser and again at its end, when the parser has read all of it. Queries
/// on the parser's own pad cannot describe another stream, and they avoid
/// the playbin locks that a state change on the engine thread holds. (The
/// group of a stream is no key: the pipeline may restamp it.)
fn install_stream_duration_probe(pad: &gst::Pad, durations: Arc<Mutex<StreamDurations>>) {
    let first_buffer_seen = AtomicBool::new(false);
    pad.add_probe(
        gst::PadProbeType::BUFFER | gst::PadProbeType::EVENT_DOWNSTREAM,
        move |pad, info| {
            let record = match info.data {
                Some(gst::PadProbeData::Event(ref event)) => match event.view() {
                    gst::EventView::StreamStart(_) => {
                        first_buffer_seen.store(false, Ordering::Relaxed);
                        false
                    }
                    gst::EventView::Eos(_) => true,
                    _ => false,
                },
                Some(gst::PadProbeData::Buffer(_)) => {
                    !first_buffer_seen.swap(true, Ordering::Relaxed)
                }
                _ => false,
            };
            if record {
                if let (Some(path), Some(duration)) =
                    (stream_file(pad), pad.query_duration::<gst::ClockTime>())
                {
                    if let Ok(mut durations) = durations.lock() {
                        durations.record(&path, Duration::from_nanos(duration.nseconds()));
                    }
                }
            }
            gst::PadProbeReturn::Ok
        },
    );
}

fn missing_plugin_detail(description: &str) -> String {
    format!("missing GStreamer plugin: {description}")
}

/// File of the pipeline input that `src` belongs to: a file source, or an
/// element of the `urisourcebin` that reads one input, which also parses
/// it. Elements that the inputs share, such as decoders, belong to none.
fn input_file(src: Option<&gst::Object>) -> Option<PathBuf> {
    let mut element = src?.clone().downcast::<gst::Element>().ok()?;
    loop {
        let factory = element.factory().map(|factory| factory.name().to_string());
        let uri = match factory.as_deref() {
            Some("urisourcebin") => element
                .property_value("uri")
                .get::<Option<String>>()
                .ok()
                .flatten(),
            Some("decodebin3" | "uridecodebin3" | "playbin3") => return None,
            _ => element
                .dynamic_cast_ref::<gst::URIHandler>()
                .filter(|handler| handler.uri_type() == gst::URIType::Src)
                .and_then(gst::prelude::URIHandlerExt::uri)
                .map(String::from),
        };
        if let Some(uri) = uri {
            return super::video_source::file_path(&uri);
        }
        element = element.parent()?.downcast::<gst::Element>().ok()?;
    }
}

/// File that the source upstream of `pad` reads.
fn stream_file(pad: &gst::Pad) -> Option<PathBuf> {
    let mut query = gst::query::Uri::new();
    if !pad.query(&mut query) {
        return None;
    }
    super::video_source::file_path(&query.uri()?)
}

fn configure_playbin_flags(playbin: &gst::Element) {
    let flags = playbin.property_value("flags");
    let Some(flags_class) = gst::glib::FlagsClass::with_type(flags.type_()) else {
        return;
    };
    let Some(tuned_flags) = flags_class
        .builder_with_value(flags.clone())
        // Matroska and ASF can also carry video or subtitles. Never let
        // playbin create a video window when opening an audio file.
        .and_then(|builder| {
            builder
                .unset_by_nick("download")
                .unset_by_nick("video")
                .unset_by_nick("text")
                .build()
        })
    else {
        return;
    };
    playbin.set_property_from_value("flags", &tuned_flags);
}

/// How the engine seeks a track.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SeekMethod {
    /// One accurate seek. Without the flag, parsers such as those of MP3
    /// and ADTS AAC estimate where the target is from the bitrate and label
    /// the audio found there with the target time, so the pipeline itself
    /// cannot tell where the seek landed, and playback is offset from the
    /// spectrogram, which seeks accurately. An accurate seek can make a
    /// parser scan, but bursts of seeks are merged, so scrubbing pays for
    /// one.
    Accurate,
    /// An accurate seek from a frame shortly before the target, which the
    /// seek locator finds and the engine adds to the parser's index first.
    /// Without it, an accurate seek in a FLAC file without a seek table
    /// parses every frame from the furthest point the parser has parsed to
    /// the target; see `seek_locate`.
    Located,
    /// DTS seeks to the key frame before the target; its position is
    /// reported as where the seek landed.
    KeyUnit,
}

impl SeekMethod {
    /// The flags of the seek.
    fn flags(self) -> gst::SeekFlags {
        match self {
            Self::Accurate | Self::Located => gst::SeekFlags::FLUSH | gst::SeekFlags::ACCURATE,
            Self::KeyUnit => gst::SeekFlags::FLUSH | gst::SeekFlags::KEY_UNIT,
        }
    }
}

/// How the engine seeks the track at `path`.
fn seek_method_for_path(path: Option<&Path>) -> SeekMethod {
    let extension = path
        .and_then(Path::extension)
        .and_then(|extension| extension.to_str());
    match extension {
        Some(extension) if extension.eq_ignore_ascii_case("flac") => SeekMethod::Located,
        _ if path.is_some_and(is_dts_file) => SeekMethod::KeyUnit,
        _ => SeekMethod::Accurate,
    }
}

/// The channel mix that the streaming thread applies, shared with the engine.
#[derive(Default)]
struct OutputMix {
    /// Odd while the engine stores a mix: a sequence lock, as the two masks
    /// only mean something together. New mutes with the solos of the old
    /// mix would let a buffer through that neither mix hears.
    version: AtomicU64,
    muted: AtomicU64,
    soloed: AtomicU64,
    /// The channels of the stream that reaches the output, or 0 before any.
    channels: AtomicU32,
}

impl OutputMix {
    /// The latest mix. A store takes a few instructions, so the streaming
    /// thread retries for no longer than the engine thread is held up in
    /// one.
    fn load(&self) -> ChannelMix {
        loop {
            let version = self.version.load(Ordering::Acquire);
            let mix = ChannelMix {
                muted: self.muted.load(Ordering::Relaxed),
                soloed: self.soloed.load(Ordering::Relaxed),
            };
            fence(Ordering::Acquire);
            if version.is_multiple_of(2) && self.version.load(Ordering::Relaxed) == version {
                return mix;
            }
            std::thread::yield_now();
        }
    }

    /// Only the engine thread stores.
    fn store(&self, mix: ChannelMix) {
        let version = self.version.load(Ordering::Relaxed);
        self.version.store(version + 1, Ordering::Relaxed);
        fence(Ordering::Release);
        self.muted.store(mix.muted, Ordering::Relaxed);
        self.soloed.store(mix.soloed, Ordering::Relaxed);
        self.version.store(version + 2, Ordering::Release);
    }
}

/// Silence channels of the decoded stream before the output mixes them down.
///
/// The probe works out the silenced channels for each buffer, so a stream
/// with other channels than the last gets the right ones from its first
/// sample, before the engine hears of it.
///
/// Muted samples are replaced with inaudible low-level noise rather
/// than hard zero.  Sustained digital silence triggers the auto-mute
/// circuit on ESS Sabre DACs (e.g. Topping DX3 Pro+) after ~10 s,
/// killing the analog output.  The alternating ±1-LSB pattern keeps
/// the detector seeing AC energy without producing audible sound.
fn install_channel_mute_probe(capsfilter: &gst::Element, output_mix: &Arc<OutputMix>) {
    let Some(src_pad) = capsfilter.static_pad("src") else {
        return;
    };
    let output_mix = Arc::clone(output_mix);
    src_pad.add_probe(gst::PadProbeType::BUFFER, move |pad, info| {
        let mix = output_mix.load();
        if mix == ChannelMix::default() {
            return gst::PadProbeReturn::Ok;
        }
        let Some(gst::PadProbeData::Buffer(ref mut buffer)) = info.data else {
            return gst::PadProbeReturn::Ok;
        };
        let Some(caps) = pad.current_caps() else {
            return gst::PadProbeReturn::Ok;
        };
        let Ok(audio) = gstreamer_audio::AudioInfo::from_caps(&caps) else {
            return gst::PadProbeReturn::Ok;
        };
        let mask = mix.silenced(audio.channels());
        if mask == 0 {
            return gst::PadProbeReturn::Ok;
        }
        let width = (audio.width() / 8) as usize;
        let noise = [true, false].map(|positive| mute_sample(audio.format_info(), positive));
        if let Ok(mut map) = buffer.make_mut().map_writable() {
            for (i, frame) in map.chunks_exact_mut(audio.bpf() as usize).enumerate() {
                let mut muted = mask;
                while muted != 0 {
                    let start = muted.trailing_zeros() as usize * width;
                    frame[start..start + width].copy_from_slice(&noise[i % 2][..width]);
                    muted &= muted - 1;
                }
            }
        }
        gst::PadProbeReturn::Ok
    });
}

/// The input is interleaved but can have any raw sample format. In
/// particular, silence in unsigned PCM is the midpoint, not zero.
fn mute_sample(format: gstreamer_audio::AudioFormatInfo, positive: bool) -> [u8; 8] {
    let mut bytes = if format.is_float() {
        let value = if positive { 1e-20 } else { -1e-20 };
        if format.width() == 32 {
            u64::from(f32::to_bits(value)).to_le_bytes()
        } else {
            f64::from(value).to_le_bytes()
        }
    } else {
        let zero = if format.is_signed() {
            0u64
        } else {
            1u64 << (format.depth() - 1)
        };
        if positive {
            zero + 1
        } else {
            zero.wrapping_sub(1)
        }
        .to_le_bytes()
    };
    if format.is_big_endian() {
        bytes[..(format.width() / 8) as usize].reverse();
    }
    bytes
}

pub(super) fn configure_device(sink: &gst::Element, device: Option<&str>) {
    // Keep WirePlumber from moving a named stream to speakers
    // before the removal reaches us. We reopen on the default
    // ourselves, paused or playing per the listener's policy.
    let mut props = gst::Structure::new_empty("props");
    if device.is_some() {
        props.set("node.dont-reconnect", "true");
        props.set("node.dont-fallback", "true");
        props.set("node.follow-default-target", "false");
    }
    sink.set_property("stream-properties", props);
    sink.set_property("device", device);
}

type Output = (gst::Element, Option<Monitor>);

fn build_output_sink() -> anyhow::Result<Output> {
    let requested = std::env::var("FERROUS_GST_OUTPUT_SINK")
        .ok()
        .filter(|sink| !sink.trim().is_empty());
    // An override (including CTest's fake sink) owns its entire route.
    // Probe on the GStreamer worker, before a saved queue can preroll.
    if !cfg!(test) && requested.is_none() {
        if let Some(monitor) = Monitor::start() {
            if let Ok(sink) = gst::ElementFactory::make("pulsesink").build() {
                return Ok((sink, Some(monitor)));
            }
        }
    }
    let output_sink_name = requested.as_deref().unwrap_or("autoaudiosink");
    gst::ElementFactory::make(output_sink_name)
        .build()
        .or_else(|_| {
            eprintln!(
                "[ferrous] failed to build output sink '{output_sink_name}', falling back to autoaudiosink"
            );
            gst::ElementFactory::make("autoaudiosink").build()
        })
        .map(|sink| (sink, None))
        .map_err(|_| {
            anyhow!("no audio output is available; install the GStreamer good plugins (autoaudiosink)")
        })
}

// Match the decoder and its diagnostic, never the translated, generic
// "Could not decode stream" error shared with damaged recordings.
fn vorbis_layout_warning(warn: &gst::message::Warning) -> bool {
    warn.error().matches(gst::StreamError::Decode)
        && warn
            .src()
            .and_then(|src| src.downcast_ref::<gst::Element>())
            .and_then(gst::Element::factory)
            .is_some_and(|factory| factory.name() == "vorbisdec")
        && warn.debug().is_some_and(|detail| {
            detail.lines().last() == Some("Using NONE channel layout for more than 8 channels")
        })
}

fn build_raw_audio_caps() -> gst::Caps {
    gst::Caps::builder("audio/x-raw").build()
}

fn build_capsfilter(caps: &gst::Caps) -> anyhow::Result<gst::Element> {
    let capsfilter = gst::ElementFactory::make("capsfilter")
        .build()
        .map_err(|_| anyhow!("missing capsfilter element"))?;
    capsfilter.set_property("caps", caps);
    Ok(capsfilter)
}

/// Select the mix on the streaming thread, after the gain stage has
/// identified the new stream. A gapless change can keep identical caps,
/// and a live layout edit need not send any new events at all.
pub(super) fn install_output_layout(
    pad: &gst::Pad,
    convert: &gst::Element,
    output: &gst::Element,
    layout: impl Fn() -> Option<super::MoggChannelMode> + Send + Sync + 'static,
    on_format: impl Fn(&gstreamer_audio::AudioInfo) + Send + Sync + 'static,
) {
    use super::MoggChannelMode;
    let output = output.downgrade();
    let convert = convert.downgrade();
    let previous = parking_lot::Mutex::new((None, None::<gst::Caps>));
    pad.add_probe(
        gst::PadProbeType::EVENT_DOWNSTREAM
            | gst::PadProbeType::BUFFER
            | gst::PadProbeType::BUFFER_LIST,
        move |pad, info| {
            let mode = layout();
            let mut last = previous.lock();
            let mut input = match &info.data {
                Some(gst::PadProbeData::Event(event)) => match event.view() {
                    gst::EventView::Caps(caps) => {
                        let caps = caps.caps().to_owned();
                        last.1 = Some(caps.clone());
                        caps
                    }
                    _ => return gst::PadProbeReturn::Ok,
                },
                _ if last.0 == mode => return gst::PadProbeReturn::Ok,
                _ => {
                    let Some(caps) = last.1.clone() else {
                        return gst::PadProbeReturn::Ok;
                    };
                    caps
                }
            };
            drop(last);
            let Ok(audio) = gstreamer_audio::AudioInfo::from_caps(&input) else {
                return gst::PadProbeReturn::Ok;
            };
            on_format(&audio);
            let stems = audio.channels() > 2
                && mode.is_some_and(|mode| {
                    mode == MoggChannelMode::Independent || audio.is_unpositioned()
                });
            // A sound server can accept wide, unpositioned audio without
            // knowing where to play it. Restore normal negotiation afterwards.
            let downmix = stems || (audio.channels() > 8 && audio.is_unpositioned());
            if let (Some(output), Some(convert)) = (output.upgrade(), convert.upgrade()) {
                let caps = gst::Caps::builder("audio/x-raw")
                    .field_if("channels", gst::IntRange::new(1i32, 2), downmix)
                    .build();
                // Reordering a narrower unpositioned stream can silence it
                // when its width does not change.
                convert.set_property_from_str(
                    "input-channels-reorder-mode",
                    if !downmix && audio.is_unpositioned() {
                        "none"
                    } else {
                        "unpositioned"
                    },
                );
                if output.property::<gst::Caps>("caps") != caps {
                    output.set_property("caps", caps);
                }
                // A fixed stereo device keeps the same output caps in both
                // modes. Change the converter's input mask so it rebuilds
                // its matrix even then, without touching the source samples.
                let remove_positions = stems && !audio.is_unpositioned();
                if remove_positions {
                    input.make_mut().set("channel-mask", gst::Bitmask(0));
                }
                if let Some(gst::PadProbeData::Event(event)) = &mut info.data {
                    if remove_positions {
                        *event = gst::event::Caps::new(&input);
                    }
                } else if !pad
                    .peer()
                    .is_some_and(|peer| peer.send_event(gst::event::Caps::new(&input)))
                {
                    // A flushing peer discards this buffer and its caps.
                    // The new segment still needs the layout change.
                    return gst::PadProbeReturn::Ok;
                }
                previous.lock().0 = mode;
            }
            gst::PadProbeReturn::Ok
        },
    );
}

/// The bin that playbin plays to: it reports format changes to analysis,
/// applies `ReplayGain`, silences muted channels, and converts to a format
/// `sink` takes.
///
/// The bin holds no queue. Playsink already reads ahead into its own queue,
/// which also gives the output its own streaming thread. When `sink`
/// controls the volume of its stream, as pulsesink does, playsink gives it
/// the volume, which the sound server applies as it plays. Otherwise
/// playsink applies the volume in an element after that queue, right before
/// this bin, and a queue here would delay each volume step, and the fade-in
/// of each track, by the second of audio it holds.
fn build_audio_output_bin(
    analysis_tx: Sender<AnalysisCommand>,
    output_mix: &Arc<OutputMix>,
    gain_stage: &Arc<GainStage>,
    sink: &gst::Element,
) -> anyhow::Result<gst::Bin> {
    let bin = gst::Bin::new();
    let raw_audio_caps = build_raw_audio_caps();
    let input_capsfilter = build_capsfilter(
        &gst::Caps::builder("audio/x-raw")
            .field("layout", "interleaved")
            .build(),
    )?;
    // Vorbis above eight channels has no speaker positions. Let audioconvert
    // average them when mixing down, leaving positioned surround alone.
    let convert = gst::ElementFactory::make("audioconvert").build()?;
    anyhow::ensure!(
        convert
            .find_property("input-channels-reorder-mode")
            .is_some()
            && convert.find_property("input-channels-reorder").is_some(),
        "audio mixing requires GStreamer base plugins 1.26 or newer"
    );
    // Allow wide input during playbin's format queries, before the first
    // caps event reaches the bin. The probe selects the actual stream mix.
    convert.set_property_from_str("input-channels-reorder", "mono");
    convert.set_property_from_str("input-channels-reorder-mode", "unpositioned");
    let resample = gst::ElementFactory::make("audioresample").build()?;
    let output_capsfilter = build_capsfilter(&raw_audio_caps)?;
    let elements = [
        &input_capsfilter,
        &convert,
        &resample,
        &output_capsfilter,
        sink,
    ];
    bin.add_many(elements)
        .context("failed to add audio output elements")?;
    gst::Element::link_many(elements).context("failed to link audio output")?;
    let ingress = input_capsfilter
        .static_pad("sink")
        .context("missing ingress pad")?;
    // Apply the gain before the mutes so it cannot scale away their noise.
    gain_stage.install(&ingress);
    let stage = Arc::clone(gain_stage);
    let mix = Arc::clone(output_mix);
    let last_rate = AtomicU64::new(0);
    install_output_layout(
        &input_capsfilter
            .static_pad("src")
            .context("missing converter input")?,
        &convert,
        &output_capsfilter,
        move || stage.layout(),
        move |audio| {
            if cfg!(feature = "profiling-logs") {
                eprintln!("[ferrous] audio sink caps change: {audio:?}");
            }
            mix.channels.store(audio.channels(), Ordering::Relaxed);
            let rate = audio.rate();
            if last_rate.swap(u64::from(rate), Ordering::Relaxed) != u64::from(rate) {
                let _ = analysis_tx.send(AnalysisCommand::SetSampleRate(rate));
            }
        },
    );
    install_channel_mute_probe(&input_capsfilter, output_mix);
    let pans = Arc::clone(gain_stage);
    let route = Arc::clone(gain_stage);
    super::channel_pan::install(
        &convert,
        move || pans.pans(),
        move |stereo| route.set_stereo(stereo),
    )?;
    let ghost = gst::GhostPad::with_target(&ingress)?;
    ghost.set_active(true)?;
    bin.add_pad(&ghost)?;
    Ok(bin)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::playback::PathRenames;
    use std::sync::TryLockError;

    #[test]
    fn muting_before_conversion_centres_the_noise_on_pcm_silence() {
        use gstreamer_audio::AudioFormat;
        gst::init().unwrap();
        for (format, plus, minus) in [
            (AudioFormat::U8, &[129][..], &[127][..]),
            (AudioFormat::U16be, &[128, 1], &[127, 255]),
            (AudioFormat::S24le, &[1, 0, 0], &[255; 3]),
        ] {
            assert_eq!(&mute_sample(format.into(), true)[..plus.len()], plus);
            assert_eq!(&mute_sample(format.into(), false)[..minus.len()], minus);
        }
    }

    #[test]
    fn a_mix_is_read_whole_while_the_engine_stores_another() {
        let solo = ChannelMix {
            muted: 0,
            soloed: 0b0001,
        };
        let mutes = ChannelMix {
            muted: 0b1100,
            soloed: 0,
        };
        let mix = Arc::new(OutputMix::default());
        mix.store(solo);
        let done = Arc::new(AtomicBool::new(false));
        let reader = {
            let mix = Arc::clone(&mix);
            let done = Arc::clone(&done);
            std::thread::spawn(move || {
                while !done.load(Ordering::Relaxed) {
                    let read = mix.load();
                    assert!(read == solo || read == mutes, "{read:?}");
                }
            })
        };
        for round in 0..200_000 {
            mix.store(if round % 2 == 0 { mutes } else { solo });
        }
        done.store(true, Ordering::Relaxed);
        reader.join().expect("every read was a whole mix");
    }

    #[test]
    fn positions_beyond_any_seek_become_the_latest_one() {
        assert_eq!(clock_time(Duration::MAX), MAX_SEEK_TIME);
        assert_eq!(clock_time(Duration::from_millis(u64::MAX)), MAX_SEEK_TIME);
        assert_eq!(
            clock_time(Duration::from_millis(1_500)),
            gst::ClockTime::from_mseconds(1_500)
        );
    }

    fn make_volume_test_runtime() -> (GstPlaybackRuntime, Receiver<PlaybackEvent>) {
        gst::init().unwrap();
        let playbin = gst::ElementFactory::make("playbin3")
            .build()
            .expect("playbin3");
        let (analysis_tx, _) = unbounded();
        let (event_tx, event_rx) = unbounded();
        let runtime = GstPlaybackRuntime::new(
            playbin,
            Arc::new(Mutex::new(GaplessQueue::new())),
            analysis_tx,
            event_tx,
            Arc::default(),
            Arc::new(Mutex::new(StreamDurations::default())),
            Arc::new(Mutex::new(StreamEndHold::default())),
        );
        runtime.playbin.set_property("volume", 1.0_f64);
        (runtime, event_rx)
    }

    #[test]
    fn a_bus_message_counted_before_it_is_queued_is_waited_for() {
        let (mut runtime, _events) = make_volume_test_runtime();
        let bus = runtime.playbin.bus().unwrap();
        // The bus handler has seen a message that is not queued yet.
        runtime.bus_count = Some(BusCount {
            posted: Arc::new(AtomicU64::new(1)),
            taken: 0,
        });
        let poster = {
            let bus = bus.clone();
            let playbin = runtime.playbin.clone();
            std::thread::spawn(move || {
                std::thread::sleep(Duration::from_millis(100));
                bus.post(gst::message::Eos::builder().src(&playbin).build())
                    .unwrap();
            })
        };
        let message = runtime.take_bus_message(&bus).expect("the counted message");
        assert!(matches!(message.view(), gst::MessageView::Eos(_)));
        poster.join().unwrap();
        // With every counted message taken, an empty bus is not waited on.
        let started = Instant::now();
        assert!(runtime.take_bus_message(&bus).is_none());
        assert!(started.elapsed() < Duration::from_millis(500));

        // The messages a new run discards count as taken.
        bus.post(gst::message::Eos::builder().src(&runtime.playbin).build())
            .unwrap();
        runtime
            .bus_count
            .as_mut()
            .unwrap()
            .posted
            .store(2, Ordering::Relaxed);
        runtime.begin_pipeline_run(false);
        assert_eq!(runtime.bus_count.as_ref().unwrap().taken, 2);
        assert!(runtime.take_bus_message(&bus).is_none());
    }

    fn playbin_gain(runtime: &GstPlaybackRuntime) -> f64 {
        runtime.playbin.property::<f64>("volume")
    }

    fn assert_gain(runtime: &GstPlaybackRuntime, expected_level: f64) {
        let expected = expected_level.powi(3);
        let actual = playbin_gain(runtime);
        assert!(
            (actual - expected).abs() < 1e-4,
            "gain {actual}, expected {expected} for level {expected_level}"
        );
    }

    #[test]
    fn volume_fade_depends_on_elapsed_time_not_tick_rate() {
        let full_scale = Duration::from_millis(200);
        for tick_ms in [1_u64, 5, 40] {
            let tick = Duration::from_millis(tick_ms);
            let mut level = 0.0_f32;
            for _ in 0..(120 / tick_ms) {
                let next = step_volume_level(level, 1.0, tick, full_scale).expect("fade running");
                assert!(next - level <= tick.as_secs_f32() / full_scale.as_secs_f32() + 1e-6);
                level = next;
            }
            assert!(
                (level - 0.6).abs() < 1e-4,
                "{tick_ms} ms ticks reached {level}"
            );
            assert_eq!(
                step_volume_level(level, 1.0, Duration::from_millis(80), full_scale),
                None
            );
        }
        assert_eq!(
            step_volume_level(0.8, 0.2, Duration::from_millis(60), full_scale),
            Some(0.5)
        );
    }

    #[test]
    fn engine_ticks_fade_volume_change_on_cubic_gain_without_snapshots() {
        let (mut runtime, events) = make_volume_test_runtime();
        runtime.snapshot.state = PlaybackState::Playing;

        runtime.set_volume(0.5);
        match events.try_recv() {
            Ok(PlaybackEvent::Snapshot(snapshot)) => {
                assert!((snapshot.volume - 0.5).abs() < f32::EPSILON);
            }
            other => panic!("expected volume snapshot, got {other:?}"),
        }
        assert_eq!(
            runtime.command_wait_timeout(Instant::now()),
            Some(VOLUME_RAMP_TICK)
        );

        let start = Instant::now();
        runtime.poll_volume_ramp(start);
        assert_gain(&runtime, 1.0);
        for tick in 1..=11 {
            runtime.poll_volume_ramp(start + VOLUME_RAMP_TICK * tick);
        }
        // 55 ms of a 220 ms full-scale fade: a quarter of the way down.
        assert_gain(&runtime, 0.75);

        runtime.poll_volume_ramp(start + Duration::from_millis(200));
        assert_gain(&runtime, 0.5);
        assert!((runtime.snapshot.volume - 0.5).abs() < f32::EPSILON);
        assert_eq!(
            runtime.command_wait_timeout(Instant::now()),
            Some(Duration::from_millis(20))
        );
        assert!(
            events.try_recv().is_err(),
            "fade steps must not emit snapshots"
        );
    }

    #[test]
    fn paused_fade_restarts_its_clock_on_resume() {
        let (mut runtime, _events) = make_volume_test_runtime();
        runtime.snapshot.state = PlaybackState::Playing;
        runtime.set_volume(0.0);
        let start = Instant::now();
        runtime.poll_volume_ramp(start);
        runtime.poll_volume_ramp(start + Duration::from_millis(55));
        assert_gain(&runtime, 0.75);

        runtime.snapshot.state = PlaybackState::Paused;
        runtime.poll_volume_ramp(start + Duration::from_millis(60));
        assert_gain(&runtime, 0.75);
        // Paused with nothing due, the engine sleeps until a wake.
        assert_eq!(runtime.command_wait_timeout(Instant::now()), None);

        runtime.snapshot.state = PlaybackState::Playing;
        let resumed = start + Duration::from_secs(5);
        runtime.poll_volume_ramp(resumed);
        assert_gain(&runtime, 0.75);
        runtime.poll_volume_ramp(resumed + Duration::from_millis(55));
        assert_gain(&runtime, 0.5);
    }

    #[test]
    fn startup_fade_waits_for_silence_hold_then_reaches_level() {
        let (mut runtime, _events) = make_volume_test_runtime();
        runtime.set_volume(0.8);
        let start = Instant::now();
        runtime.snapshot.state = PlaybackState::Playing;
        runtime.applied_volume = 0.0;
        runtime.playbin.set_property("volume", 0.0_f64);
        runtime.output_rise = OutputRise::StartupFade;
        runtime.startup_ramp_hold_left = Some(Duration::from_millis(80));

        runtime.poll_volume_ramp(start);
        runtime.poll_volume_ramp(start + Duration::from_millis(40));
        assert_gain(&runtime, 0.0);
        assert_eq!(
            runtime.command_wait_timeout(Instant::now()),
            Some(VOLUME_RAMP_TICK)
        );
        let hold_end = start + Duration::from_millis(80);
        runtime.poll_volume_ramp(hold_end);
        assert_gain(&runtime, 0.0);
        runtime.poll_volume_ramp(hold_end + Duration::from_millis(45));
        assert_gain(&runtime, 0.5);
        runtime.poll_volume_ramp(hold_end + Duration::from_millis(90));
        assert_gain(&runtime, 0.8);
        assert!(!runtime.startup_gain_ramp());
        assert_eq!(
            runtime.command_wait_timeout(Instant::now()),
            Some(Duration::from_millis(20))
        );
    }

    #[test]
    fn successor_uri_is_handed_over_under_the_queue_lock() {
        let dir = std::env::temp_dir();
        let (a, b, renamed) = (
            dir.join("a.wav"),
            dir.join("b.wav"),
            dir.join("renamed b.wav"),
        );
        let queue = Mutex::new(GaplessQueue::new());
        let _ = queue.lock().unwrap().set_queue(vec![a.clone(), b.clone()]);
        let durations = Mutex::new(StreamDurations::default());
        durations.lock().unwrap().start_run(a);
        let (analysis_tx, analysis_rx) = unbounded();
        let mut handed = None;
        stage_successor(&queue, &durations, &analysis_tx, &GainStage::new(), |uri| {
            // A rename cannot reach the queue between staging and handover.
            assert!(matches!(queue.try_lock(), Err(TryLockError::WouldBlock)));
            handed = Some(uri.to_owned());
        });
        assert_eq!(handed, file_uri(&b));
        assert!(matches!(
            analysis_rx.try_recv(),
            Ok(AnalysisCommand::PrepareGaplessContinuation { path }) if path == b
        ));

        // A rename after the handover leaves the stream on the file the
        // pipeline reads.
        queue
            .lock()
            .unwrap()
            .remap_paths(&PathRenames::from([(b.clone(), renamed.clone())]));
        durations
            .lock()
            .unwrap()
            .record(&b, Duration::from_millis(1_200));
        let committed = queue.lock().unwrap().commit_gapless();
        assert_eq!(committed.map(|committed| committed.path), Some(renamed));
        durations.lock().unwrap().commit();
        assert_eq!(
            durations.lock().unwrap().current(),
            Some(Duration::from_millis(1_200))
        );
    }

    #[test]
    fn handover_records_the_file_that_the_successor_opened() {
        let dir =
            std::env::temp_dir().join(format!("ferrous-handover-open-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (a, b) = (dir.join("a.wav"), dir.join("b.wav"));
        let queue = Mutex::new(GaplessQueue::new());
        let _ = queue.lock().unwrap().set_queue(vec![a.clone(), b.clone()]);
        let durations = Mutex::new(StreamDurations::default());
        durations.lock().unwrap().start_run(a);
        let (analysis_tx, _analysis_rx) = unbounded();
        let stream = stage_successor(&queue, &durations, &analysis_tx, &GainStage::new(), |_| {
            std::fs::write(&b, b"").unwrap();
        })
        .expect("B handed over");
        let serial = durations.lock().unwrap().streams[1].serial;
        // Not read under the queue lock: a rename meanwhile finds that
        // what B's source found is not known. The run itself has not been
        // started.
        assert_eq!(
            durations.lock().unwrap().opened_files(),
            vec![(1, serial, None)]
        );
        record_opened(&stream);
        let found = file_id(&b);
        assert!(found.is_some());
        assert_eq!(
            durations.lock().unwrap().opened_files(),
            vec![(1, serial, found)]
        );
        // A tag save replaces B's file, which its source reads on.
        crate::safe_save::rewrite_via_temp_copy(&b, |_| Ok(())).unwrap();
        assert_ne!(file_id(&b), found);
        assert_eq!(
            durations.lock().unwrap().opened_files(),
            vec![(1, serial, file_id(&b))]
        );
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn stream_durations_keep_only_the_streams_still_needed() {
        let (a, b) = (PathBuf::from("/music/a.wav"), PathBuf::from("/music/b.wav"));
        let seconds = Duration::from_secs;
        let mut durations = StreamDurations::default();
        durations.start_run(b.clone());
        durations.start_run(a.clone());
        // Not a stream of this run.
        durations.record(&b, seconds(1));
        assert_eq!(durations.current(), None);
        durations.record(&a, seconds(4));
        durations.hand_over(b.clone());
        durations.hand_over(a.clone());
        // A file queued twice has one duration.
        durations.record(&a, seconds(5));
        assert_eq!(durations.current(), Some(seconds(5)));

        durations.commit();
        assert_eq!(durations.current(), None, "B has not reported yet");
        durations.record(&b, seconds(1));
        assert_eq!(durations.current(), Some(seconds(1)));
        durations.commit();
        assert_eq!(durations.current(), Some(seconds(5)));
        durations.commit();
        assert!(durations.streams.is_empty());
    }

    #[test]
    fn gst_position_trace_computes_signed_delta_ms_and_flags_large_backward_jumps() {
        let trace = gst_position_trace(Duration::from_millis(6_880), Duration::from_millis(7_050));
        assert_eq!(trace.previous, 6_880);
        assert_eq!(trace.current, 7_050);
        assert_eq!(trace.delta, 170);
        assert!(!trace.jumped_backward);

        let trace = gst_position_trace(Duration::from_secs(15), Duration::from_millis(800));
        assert_eq!(trace.delta, -14_200);
        assert!(trace.jumped_backward);
    }

    fn at(millis: u64) -> MonotonicTime {
        MonotonicTime::from_nanos(1_000_000_000_000).saturating_add(Duration::from_millis(millis))
    }

    #[test]
    fn gapless_successor_starts_where_the_previous_track_ends() {
        // The previous track was at 3.8 s of 4 s at 0 ms; the switch is
        // committed at 15 ms, and the successor starts at 200 ms.
        let start = gapless_successor_start(
            Duration::from_millis(3_800),
            at(0),
            Duration::from_secs(4),
            at(15),
        );
        assert_eq!(start, at(200));
        // A track that already ended starts its successor now.
        let late = gapless_successor_start(
            Duration::from_millis(3_800),
            at(0),
            Duration::from_secs(4),
            at(500),
        );
        assert_eq!(late, at(500));
    }

    #[test]
    fn output_applies_a_segment_once_the_next_item_reaches_it() {
        let segments = OutputSegments::default();
        let (first, second) = (gst::GroupId::next(), gst::GroupId::next());
        assert_eq!(segments.applied(), OutputSegment::Of(None));
        segments.reach(OutputItem::StreamStart(Some(first)));
        assert_eq!(segments.applied(), OutputSegment::Of(None));
        // The output handles the segment after the probe has seen it.
        segments.reach(OutputItem::Segment);
        assert_eq!(segments.applied(), OutputSegment::Changing);
        segments.reach(OutputItem::Other);
        assert_eq!(segments.applied(), OutputSegment::Of(Some(first)));

        // A gapless successor: the output reports its start and still
        // applies the previous stream's segment, until the successor's
        // reaches it and the next item follows.
        segments.reach(OutputItem::StreamStart(Some(second)));
        assert_eq!(segments.applied(), OutputSegment::Of(Some(first)));
        segments.reach(OutputItem::Segment);
        assert_eq!(segments.applied(), OutputSegment::Changing);
        segments.reach(OutputItem::Other);
        assert_eq!(segments.applied(), OutputSegment::Of(Some(second)));

        // A new segment of the same stream, such as after a seek, keeps it.
        segments.reach(OutputItem::Segment);
        assert_eq!(segments.applied(), OutputSegment::Of(Some(second)));
        segments.reach(OutputItem::Other);
        assert_eq!(segments.applied(), OutputSegment::Of(Some(second)));

        // A stream that ends right after its segment has applied it when
        // the next stream starts.
        let third = gst::GroupId::next();
        segments.reach(OutputItem::StreamStart(Some(third)));
        segments.reach(OutputItem::Segment);
        segments.reach(OutputItem::StreamStart(None));
        assert_eq!(segments.applied(), OutputSegment::Of(Some(third)));
        segments.reach(OutputItem::Segment);
        assert_eq!(segments.applied(), OutputSegment::Changing);
        segments.reach(OutputItem::Other);
        assert_eq!(segments.applied(), OutputSegment::Of(None));
    }

    #[test]
    fn gst_clock_trace_converts_unknown_clock_values_to_negative_one() {
        let trace = gst_clock_trace(
            gst::State::Playing,
            gst::State::VoidPending,
            None,
            None,
            None,
        );
        assert_eq!(trace.current_state, gst::State::Playing);
        assert_eq!(trace.pending_state, gst::State::VoidPending);
        assert_eq!(trace.running, -1);
        assert_eq!(trace.clock, -1);
        assert_eq!(trace.base, -1);
    }

    #[test]
    fn seeks_are_accurate_except_for_dts_and_located_for_flac() {
        for path in [
            "/tmp/test.mp3",
            "/tmp/test.aac",
            "/tmp/test.ogg",
            "/tmp/test.ac3",
        ] {
            assert_eq!(
                seek_method_for_path(Some(Path::new(path))),
                SeekMethod::Accurate,
                "{path}"
            );
        }
        for path in ["/tmp/test.flac", "/tmp/TEST.FLAC"] {
            assert_eq!(
                seek_method_for_path(Some(Path::new(path))),
                SeekMethod::Located,
                "{path}"
            );
        }
        assert_eq!(
            seek_method_for_path(Some(Path::new("/tmp/test.dts"))),
            SeekMethod::KeyUnit
        );
        assert_eq!(seek_method_for_path(None), SeekMethod::Accurate);

        let accurate = SeekMethod::Accurate.flags();
        assert_eq!(accurate, gst::SeekFlags::FLUSH | gst::SeekFlags::ACCURATE);
        // A located seek is an accurate one.
        assert_eq!(SeekMethod::Located.flags(), accurate);
        assert_eq!(
            SeekMethod::KeyUnit.flags(),
            gst::SeekFlags::FLUSH | gst::SeekFlags::KEY_UNIT
        );
    }
}

/// The latest time a seek can go to: seeks take a signed 64-bit time.
const MAX_SEEK_TIME: gst::ClockTime = gst::ClockTime::from_nseconds(i64::MAX.unsigned_abs());

/// `position` as a clock time a seek can go to, at most [`MAX_SEEK_TIME`].
/// `from_nseconds` also panics on `u64::MAX`, which is
/// `GST_CLOCK_TIME_NONE`.
fn clock_time(position: Duration) -> gst::ClockTime {
    let nanos = u64::try_from(position.as_nanos()).unwrap_or(u64::MAX);
    gst::ClockTime::from_nseconds(nanos.min(MAX_SEEK_TIME.nseconds()))
}

fn file_uri(path: &Path) -> Option<String> {
    url::Url::from_file_path(path).ok().map(|u| u.to_string())
}

/// Integration test for MP3 files that have both ID3 and APE tags.
/// Reproduces the pipeline setup used by the real engine (custom
/// typefinders + source probe + analysis audio sink) to catch
/// `not-linked` regressions from GStreamer version bumps.
#[cfg(all(test, feature = "gst"))]
mod gst_integration_tests {
    use super::*;
    use crate::playback::pipeline_trace::PipelineTrace;
    use crate::playback::replay_gain::GainTags;
    use crate::playback::source_activation::race::{
        race_type_finding_with_activation, ActivationRace,
    };
    use crate::playback::PathRenames;

    fn wait_for_playing_or_error(
        playbin: &gst::Element,
        trace: &PipelineTrace,
        timeout_secs: u64,
    ) -> Result<(), String> {
        let bus = playbin.bus().expect("bus");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(timeout_secs);
        while std::time::Instant::now() < deadline {
            let Some(msg) = bus.timed_pop(gst::ClockTime::from_mseconds(100)) else {
                continue;
            };
            match msg.view() {
                gst::MessageView::Error(err) => {
                    return Err(format!(
                        "GStreamer error from {:?}: {} ({:?})",
                        err.src().map(gstreamer::prelude::GstObjectExt::path_string),
                        err.error(),
                        err.debug()
                    ));
                }
                gst::MessageView::StateChanged(sc) => {
                    if sc.src().is_some_and(|s| s == playbin) && sc.current() == gst::State::Playing
                    {
                        return Ok(());
                    }
                }
                _ => {}
            }
        }
        Err(trace.report("timeout waiting for Playing state", ""))
    }

    #[test]
    fn mogg_layout_change_during_a_flush_reaches_the_first_buffer_after_seek() {
        use crate::playback::MoggChannelMode::{Automatic, Independent};
        gst::init().unwrap();
        let convert = gst::ElementFactory::make("audioconvert").build().unwrap();
        let output = build_capsfilter(&build_raw_audio_caps()).unwrap();
        let pad = gst::Pad::builder(gst::PadDirection::Src).build();
        let peer = gst::Pad::builder_from_template(&convert.pad_template("sink").unwrap())
            .chain_function(|_, _, _| Ok(gst::FlowSuccess::Ok))
            .build();
        pad.link(&peer).unwrap();
        pad.set_active(true).unwrap();
        peer.set_active(true).unwrap();
        let mode = Arc::new(parking_lot::Mutex::new(Independent));
        let current = mode.clone();
        install_output_layout(
            &pad,
            &convert,
            &output,
            move || Some(*current.lock()),
            |_| {},
        );
        let caps = gst::Caps::builder("audio/x-raw")
            .field("format", "F32LE")
            .field("layout", "interleaved")
            .field("rate", 48_000i32)
            .field("channels", 6i32)
            .field("channel-mask", gst::Bitmask(0x3f))
            .build();
        let segment = gst::event::Segment::new(&gst::FormattedSegment::<gst::ClockTime>::new());
        assert!(pad.push_event(gst::event::StreamStart::new("stems")));
        assert!(pad.push_event(gst::event::Caps::new(&caps)));
        assert!(pad.push_event(segment.clone()));
        assert_ne!(peer.current_caps(), Some(caps.clone()));

        // The downstream pad starts flushing while a buffer is in flight.
        assert!(peer.send_event(gst::event::FlushStart::new()));
        *mode.lock() = Automatic;
        assert_eq!(pad.push(gst::Buffer::new()), Err(gst::FlowError::Flushing));
        assert!(peer.send_event(gst::event::FlushStop::new(true)));
        assert!(peer.send_event(segment));
        pad.push(gst::Buffer::new()).unwrap();
        assert_eq!(peer.current_caps(), Some(caps));
    }

    #[test]
    fn unpositioned_pan_requires_stereo_output() {
        for (channels, out) in [(4, 4), (10, 1), (10, 2)] {
            unpositioned_output(channels, out);
        }
    }

    fn unpositioned_output(channels: i32, out: i32) {
        gst::init().unwrap();
        let caps = gst::Caps::builder("audio/x-raw")
            .field("format", "S16LE")
            .field("layout", "interleaved")
            .field("rate", 48_000i32)
            .field("channels", channels)
            .field("channel-mask", gst::Bitmask(0))
            .build();
        let source = gstreamer_app::AppSrc::builder()
            .caps(&caps)
            .format(gst::Format::Time)
            .build();
        let sink_caps = gst::Caps::builder("audio/x-raw")
            .field("channels", out)
            .field("format", "S16LE")
            .build();
        let sink = gstreamer_app::AppSink::builder()
            .caps(&sink_caps)
            .sync(false)
            .build();
        let (tx, _rx) = unbounded();
        let stage = GainStage::new();
        let snapshot = PlaybackSnapshot {
            track_token: 7,
            channel_pans: Arc::from([-100, 100]),
            ..PlaybackSnapshot::default()
        };
        stage.start_run(TrackPick::Other, &snapshot);
        let output =
            build_audio_output_bin(tx, &Arc::default(), &stage, sink.upcast_ref()).unwrap();
        let pipeline = gst::Pipeline::new();
        pipeline
            .add_many([source.upcast_ref::<gst::Element>(), output.upcast_ref()])
            .unwrap();
        source.link(&output).unwrap();
        let mut samples = [1000i16, -2000, 3000, -4000].map(i16::to_le_bytes).concat();
        samples.resize(usize::try_from(channels).unwrap() * 2, 0);
        source
            .push_buffer(gst::Buffer::from_mut_slice(samples.clone()))
            .unwrap();
        source.end_of_stream().unwrap();
        pipeline.set_state(gst::State::Playing).unwrap();
        let sample = sink.try_pull_sample(gst::ClockTime::from_seconds(2));
        pipeline.set_state(gst::State::Null).unwrap();
        let sample = sample.expect("negotiated output");
        let data = sample.buffer().unwrap().map_readable().unwrap();
        if out == 4 {
            assert_eq!(data.as_slice(), samples);
        } else {
            let pcm: Vec<_> = data
                .chunks_exact(2)
                .map(|pair| i16::from_le_bytes(pair.try_into().unwrap()))
                .collect();
            let expected = if out == 1 {
                &[-200][..]
            } else {
                &[0, -300][..]
            };
            assert_eq!(pcm.len(), expected.len());
            for (actual, expected) in pcm.iter().zip(expected) {
                assert!(actual.abs_diff(*expected) <= 1, "{pcm:?}");
            }
        }
        let observed = PlaybackSnapshot {
            stereo_mix: stage.stereo_mix(&snapshot),
            ..snapshot
        };
        assert_eq!(observed.pan_channels(), if out == 2 { 10 } else { 0 });
    }

    #[test]
    fn output_bin_reports_native_format_without_a_pcm_analysis_branch() {
        gst::init().unwrap();
        for (rate, channels) in [(192_000i32, 6i32), (44_100, 2)] {
            let (analysis_tx, analysis_rx) = unbounded();
            let sink = gst::ElementFactory::make("fakesink")
                .property("sync", false)
                .build()
                .unwrap();
            let bin =
                build_audio_output_bin(analysis_tx, &Arc::default(), &GainStage::new(), &sink)
                    .unwrap();
            let factories: Vec<_> = bin
                .children()
                .iter()
                .filter_map(|element| element.factory().map(|factory| factory.name().to_string()))
                .collect();
            assert!(!factories
                .iter()
                .any(|name| name == "appsink" || name == "tee"));
            // A queue would delay the volume that playsink applies before
            // the bin.
            assert!(!factories.iter().any(|name| name == "queue"));
            assert_eq!(
                factories
                    .iter()
                    .filter(|name| *name == "audioresample")
                    .count(),
                1
            );
            let source = gst::ElementFactory::make("audiotestsrc")
                .property("num-buffers", 3i32)
                .build()
                .unwrap();
            let caps = gst::Caps::builder("audio/x-raw")
                .field("rate", rate)
                .field("channels", channels)
                .build();
            let filter = build_capsfilter(&caps).unwrap();
            let pipeline = gst::Pipeline::new();
            pipeline
                .add_many([&source, &filter, bin.upcast_ref()])
                .unwrap();
            gst::Element::link_many([&source, &filter, bin.upcast_ref()]).unwrap();
            pipeline.set_state(gst::State::Playing).unwrap();
            let bus = pipeline.bus().unwrap();
            let result = bus.timed_pop_filtered(
                gst::ClockTime::from_seconds(2),
                &[gst::MessageType::Eos, gst::MessageType::Error],
            );
            pipeline.set_state(gst::State::Null).unwrap();
            assert!(
                matches!(
                    result.as_ref().map(|message| message.view()),
                    Some(gst::MessageView::Eos(_))
                ),
                "{result:?}"
            );
            assert!(
                matches!(analysis_rx.try_recv(), Ok(AnalysisCommand::SetSampleRate(value)) if value == u32::try_from(rate).unwrap())
            );
            assert!(analysis_rx.try_recv().is_err());
        }
    }

    /// The engine runtime on a playbin3 that plays into a clocked fakesink.
    struct TestEngine {
        runtime: GstPlaybackRuntime,
        bus: gst::Bus,
        events: Receiver<PlaybackEvent>,
        _analysis: Receiver<AnalysisCommand>,
        trace: PipelineTrace,
    }

    impl TestEngine {
        fn new() -> Self {
            gst::init().unwrap();
            let playbin = gst::ElementFactory::make("playbin3")
                .build()
                .expect("playbin3");
            let sink = gst::ElementFactory::make("fakesink")
                .property("sync", true)
                .build()
                .unwrap();
            playbin.set_property("audio-sink", &sink);
            let bus = playbin.bus().expect("bus");
            let (analysis_tx, analysis) = unbounded();
            let (event_tx, events) = unbounded();
            let mut runtime = GstPlaybackRuntime::new(
                playbin,
                Arc::new(Mutex::new(GaplessQueue::new())),
                analysis_tx,
                event_tx,
                Arc::default(),
                Arc::new(Mutex::new(StreamDurations::default())),
                Arc::new(Mutex::new(StreamEndHold::default())),
            );
            runtime.output_segments = OutputSegments::observe(&sink);
            Self {
                trace: PipelineTrace::new(&runtime.playbin),
                runtime,
                bus,
                events,
                _analysis: analysis,
            }
        }

        /// Pass bus messages to the runtime until the playbin plays or fails.
        fn wait_until_playing(&mut self) -> Result<(), String> {
            let deadline = Instant::now() + Duration::from_secs(5);
            while Instant::now() < deadline {
                let Some(msg) = self.bus.timed_pop(gst::ClockTime::from_mseconds(20)) else {
                    continue;
                };
                let error = match msg.view() {
                    gst::MessageView::Error(err) => Some(err.error().to_string()),
                    _ => None,
                };
                let playing = matches!(msg.view(), gst::MessageView::StateChanged(changed)
                    if changed.src().is_some_and(|src| src == &self.runtime.playbin)
                        && changed.current() == gst::State::Playing);
                self.runtime.handle_bus_message(&msg);
                if let Some(error) = error {
                    return Err(error);
                }
                if playing {
                    return Ok(());
                }
            }
            let snapshot = &self.runtime.snapshot;
            let details = format!(
                "  snapshot: {:?}, row {:?}, current {:?}\n",
                snapshot.state, snapshot.current_queue_index, snapshot.current
            );
            Err(self
                .trace
                .report("timeout waiting for Playing state", &details))
        }

        fn current_uri(&self) -> Option<String> {
            self.runtime.playbin.property("current-uri")
        }
    }

    fn at(millis: u64) -> MonotonicTime {
        MonotonicTime::from_nanos(1_000_000_000_000).saturating_add(Duration::from_millis(millis))
    }

    /// A runtime that just switched gaplessly to a successor that starts at
    /// 50 ms, while its output still applies the previous stream's segment.
    /// Returns the output's segments, to apply the successor's, and the
    /// previous stream's group.
    fn after_gapless_switch() -> (TestEngine, Arc<OutputSegments>, gst::GroupId) {
        let mut engine = TestEngine::new();
        let runtime = &mut engine.runtime;
        let (previous, successor) = (gst::GroupId::next(), gst::GroupId::next());
        let segments = Arc::new(OutputSegments::default());
        for item in [
            OutputItem::StreamStart(Some(previous)),
            OutputItem::Segment,
            OutputItem::Other,
            OutputItem::StreamStart(Some(successor)),
        ] {
            segments.reach(item);
        }
        runtime.output_segments = Arc::clone(&segments);
        runtime.last_stream_group = Some(successor);
        runtime.snapshot.position = Duration::ZERO;
        runtime.snapshot.position_sampled_at = at(50);
        runtime.snapshot.position_advancing = true;
        runtime.snapshot.duration = Duration::from_secs(4);
        (engine, segments, previous)
    }

    /// Let the output apply the segment of the stream that started last.
    fn apply_segment(segments: &OutputSegments) {
        segments.reach(OutputItem::Segment);
        segments.reach(OutputItem::Other);
    }

    /// Report `position`, read at `now`, as `sample_pipeline_position`
    /// would from the runtime's output.
    fn read_position(
        runtime: &mut GstPlaybackRuntime,
        position: Duration,
        now: MonotonicTime,
        advancing: bool,
    ) -> bool {
        let current_stream = runtime.output_applies_current_stream();
        runtime.apply_position_read(position, now, advancing, current_stream)
    }

    #[test]
    fn pause_before_the_successors_segment_applies_stops_the_position_at_once() {
        let (mut engine, segments, _) = after_gapless_switch();
        let runtime = &mut engine.runtime;
        let reading = Duration::from_millis(350);
        assert!(!read_position(runtime, reading, at(400), true));
        assert!(runtime.snapshot.position_advancing);

        // Paused there: the position stops advancing at once, where the
        // sample from the switch has reached.
        assert!(read_position(runtime, reading, at(400), false));
        assert!(!runtime.snapshot.position_advancing);
        assert_eq!(runtime.snapshot.position, Duration::from_millis(350));
        assert_eq!(runtime.snapshot.position_sampled_at, at(400));

        // And stays there, before the successor's segment applies and
        // after.
        for millis in [450, 600] {
            assert!(!read_position(runtime, reading, at(millis), false));
            assert!(!runtime.snapshot.position_advancing);
            assert_eq!(runtime.snapshot.position, reading);
        }
        apply_segment(&segments);
        assert!(!read_position(runtime, reading, at(2_000), false));
        assert_eq!(runtime.snapshot.position, reading);
    }

    #[test]
    fn successor_readings_apply_once_the_output_applies_its_segment() {
        let (mut engine, segments, _) = after_gapless_switch();
        let runtime = &mut engine.runtime;
        // Before its segment applies, no reading is the successor's.
        assert!(!read_position(
            runtime,
            Duration::from_millis(40),
            at(90),
            true
        ));
        assert_eq!(runtime.snapshot.position, Duration::ZERO);
        assert_eq!(runtime.snapshot.position_sampled_at, at(50));

        // Then the successor's readings are taken as they are, also those
        // that match the timeline of a previous track of 200 ms.
        apply_segment(&segments);
        assert!(read_position(
            runtime,
            Duration::from_millis(350),
            at(400),
            true
        ));
        assert_eq!(runtime.snapshot.position, Duration::from_millis(350));
        assert_eq!(runtime.snapshot.position_sampled_at, at(400));
        assert!(runtime.snapshot.position_advancing);
    }

    #[test]
    fn previous_streams_reading_keeps_the_successors_sample_while_advancing() {
        // The Repeat-One replay from #187: the pipeline still answers from
        // the previous pass right after the switch.
        let (mut engine, _segments, _) = after_gapless_switch();
        let runtime = &mut engine.runtime;
        assert!(!read_position(
            runtime,
            Duration::from_millis(3_900),
            at(60),
            true
        ));
        assert_eq!(runtime.snapshot.position, Duration::ZERO);
        assert_eq!(runtime.snapshot.position_sampled_at, at(50));
        assert!(runtime.snapshot.position_advancing);
    }

    #[test]
    fn successors_reading_keeps_the_previous_tracks_sample_until_its_start_is_seen() {
        // The output applies the successor's segment before the engine has
        // seen the successor start, and reports its start.
        let (mut engine, segments, previous) = after_gapless_switch();
        let runtime = &mut engine.runtime;
        runtime.last_stream_group = Some(previous);
        runtime.snapshot.position = Duration::from_millis(3_800);
        apply_segment(&segments);
        assert!(!read_position(runtime, Duration::ZERO, at(150), true));
        assert_eq!(runtime.snapshot.position, Duration::from_millis(3_800));
        assert_eq!(runtime.snapshot.position_sampled_at, at(50));
    }

    #[test]
    fn stream_without_a_group_reports_the_pipelines_position() {
        let (mut engine, segments, _) = after_gapless_switch();
        let runtime = &mut engine.runtime;
        runtime.last_stream_group = None;
        assert!(read_position(
            runtime,
            Duration::from_millis(3_900),
            at(60),
            true
        ));
        assert_eq!(runtime.snapshot.position, Duration::from_millis(3_900));
        segments.reach(OutputItem::StreamStart(None));
        apply_segment(&segments);
        runtime.last_stream_group = Some(gst::GroupId::next());
        assert!(read_position(
            runtime,
            Duration::from_millis(10),
            at(70),
            true
        ));
        assert_eq!(runtime.snapshot.position, Duration::from_millis(10));
    }

    impl Drop for TestEngine {
        fn drop(&mut self) {
            // As the engine ends its runs (see `InputSwitches::end_run`).
            let _ = self.runtime.set_pipeline_state(gst::State::Null);
        }
    }

    fn tone_fixtures(test: &str, names: &[&str]) -> (PathBuf, Vec<PathBuf>) {
        let dir = std::env::temp_dir().join(format!("ferrous-{test}-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let paths = names
            .iter()
            .map(|name| {
                let path = dir.join(name);
                std::fs::write(&path, include_bytes!("../analysis/fixtures/seek-tone.mp3"))
                    .unwrap();
                path
            })
            .collect();
        (dir, paths)
    }

    #[test]
    fn a_runtime_built_without_the_engine_holds_back_type_finding() {
        // The runtime connects the hold itself, so a pipeline run that a
        // test engine starts cannot deadlock in GStreamer issue 4472 either.
        let (dir, paths) = tone_fixtures("activation-hold", &["a.mp3"]);
        let mut engine = TestEngine::new();
        let race = race_type_finding_with_activation(&engine.runtime.playbin, &paths[0]);
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("track plays");
        assert_eq!(*race.lock().unwrap(), Some(ActivationRace::TypeFindingHeld));
        drop(engine);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn renamed_next_track_plays_from_its_new_path() {
        let (dir, paths) = tone_fixtures("rename-next", &["a.mp3", "b.mp3"]);
        let renamed = dir.join("renamed b.mp3");
        let mut engine = TestEngine::new();
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("first track plays");

        std::fs::rename(&paths[1], &renamed).unwrap();
        while engine.events.try_recv().is_ok() {}
        engine
            .runtime
            .apply_command(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (paths[1].clone(), renamed.clone()),
            ]))));
        assert!(matches!(
            engine.events.try_recv(),
            Ok(PlaybackEvent::PathsRemapped)
        ));
        assert_eq!(engine.runtime.snapshot.current.as_ref(), Some(&paths[0]));
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);

        engine.runtime.apply_command(PlaybackCommand::Next);
        engine.wait_until_playing().expect("renamed track plays");
        engine.runtime.apply_command(PlaybackCommand::Poll);

        assert_eq!(engine.runtime.snapshot.current.as_ref(), Some(&renamed));
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(1));
        assert_eq!(engine.current_uri(), file_uri(&renamed));
        for event in engine.events.try_iter() {
            match event {
                PlaybackEvent::Snapshot(snapshot) => {
                    assert_ne!(snapshot.current.as_ref(), Some(&paths[1]));
                }
                PlaybackEvent::TrackChanged { path, .. } => assert_eq!(path, renamed),
                _ => {}
            }
        }
        drop(engine);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn renamed_current_track_replays_after_stop() {
        let (dir, paths) = tone_fixtures("rename-current", &["current.mp3"]);
        let renamed = dir.join("renamed current.mp3");
        let mut engine = TestEngine::new();
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("track plays");

        std::fs::rename(&paths[0], &renamed).unwrap();
        while engine.events.try_recv().is_ok() {}
        engine
            .runtime
            .apply_command(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (paths[0].clone(), renamed.clone()),
            ]))));
        assert!(matches!(
            engine.events.try_recv(),
            Ok(PlaybackEvent::PathsRemapped)
        ));
        assert!(matches!(
            engine.events.try_recv(),
            Ok(PlaybackEvent::Snapshot(snapshot))
                if snapshot.current.as_ref() == Some(&renamed)
                    && snapshot.state == PlaybackState::Playing
        ));
        assert_eq!(
            engine.runtime.playbin.current_state(),
            gst::State::Playing,
            "the rename does not interrupt the open stream"
        );

        engine.runtime.apply_command(PlaybackCommand::Stop);
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("renamed track replays");
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
        assert_eq!(engine.current_uri(), file_uri(&renamed));
        drop(engine);
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// How an output of the `parsebin` of a source was exposed, and what
    /// reached the output's peer first.
    #[derive(Debug, Default)]
    struct ParsedOutput {
        /// The output had its stream collection when it was exposed.
        had_collection: bool,
        /// The output held its data when it was exposed.
        held: bool,
        /// The collection reached the peer before any buffer, if either
        /// has reached it.
        collection_first: Option<bool>,
    }

    /// Record how `parsebin` exposes each output in the sources of
    /// `playbin`. Connected after the runtime, so it sees each output as
    /// the runtime has left it.
    fn watch_parsed_outputs(playbin: &gst::Element) -> Arc<Mutex<Vec<Arc<Mutex<ParsedOutput>>>>> {
        let outputs = Arc::new(Mutex::new(Vec::new()));
        let added = Arc::clone(&outputs);
        playbin.connect("deep-element-added", false, move |values| {
            let bin = values.get(1)?.get::<gst::Element>().ok()?;
            let element = values.get(2)?.get::<gst::Element>().ok()?;
            let factory = |element: &gst::Element| element.factory().map(|f| f.name().to_string());
            if factory(&element).as_deref() != Some("parsebin")
                || factory(&bin).as_deref() != Some("urisourcebin")
            {
                return None;
            }
            let added = Arc::clone(&added);
            element.connect_pad_added(move |_, pad| {
                let output = Arc::new(Mutex::new(ParsedOutput {
                    had_collection: pad
                        .sticky_event::<gst::event::StreamCollection>(0)
                        .is_some(),
                    held: pad.is_blocked(),
                    collection_first: None,
                }));
                added.lock().unwrap().push(Arc::clone(&output));
                pad.connect_linked(move |_, peer| {
                    let output = Arc::clone(&output);
                    peer.add_probe(
                        gst::PadProbeType::BUFFER | gst::PadProbeType::EVENT_DOWNSTREAM,
                        move |_, info| {
                            let collection = match &info.data {
                                Some(gst::PadProbeData::Buffer(_)) => false,
                                Some(gst::PadProbeData::Event(event))
                                    if event.type_() == gst::EventType::StreamCollection =>
                                {
                                    true
                                }
                                _ => return gst::PadProbeReturn::Ok,
                            };
                            output.lock().unwrap().collection_first = Some(collection);
                            gst::PadProbeReturn::Remove
                        },
                    );
                });
            });
            None
        });
        outputs
    }

    #[test]
    fn parsed_streams_reach_decodebin3_after_their_collection_also_after_stop() {
        // GStreamer 1.24's parsebin sends the collection of a stream only
        // after letting its data through, and decodebin3 links a parsed
        // input only once the collection has arrived. A first buffer that
        // went ahead failed the run with not-linked (#207).
        let (dir, paths) = tone_fixtures("collection-order", &["a.mp3"]);
        let mut engine = TestEngine::new();
        let outputs = watch_parsed_outputs(&engine.runtime.playbin);
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("track plays");
        engine.runtime.apply_command(PlaybackCommand::Stop);
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_playing().expect("track replays");

        let outputs = outputs.lock().unwrap();
        assert_eq!(outputs.len(), 2, "one parsed output in each run");
        for output in outputs.iter() {
            let output = output.lock().unwrap();
            // An output exposed without its collection, as in 1.24, holds
            // its data; from 1.25.1 the output has it.
            assert_eq!(output.held, !output.had_collection, "{output:?}");
            assert_eq!(output.collection_first, Some(true), "{output:?}");
        }
        drop(outputs);
        drop(engine);
        std::fs::remove_dir_all(dir).unwrap();
    }

    fn make_full_analysis_sink() -> gst::Bin {
        let (analysis_tx, _) = unbounded();
        let sink = gst::ElementFactory::make("fakesink")
            .property("sync", false)
            .build()
            .unwrap();
        build_audio_output_bin(analysis_tx, &Arc::default(), &GainStage::new(), &sink).unwrap()
    }

    /// Full app pipeline pattern: custom typefinders, source probe and
    /// full analysis sink.  Verifies that MP3 files with APE tags
    /// play correctly (regression test for apedemux rank demotion).
    #[test]
    fn playbin3_mp3_with_typefinders_and_full_sink() {
        gst::init().unwrap();
        for plugin in ["id3demux", "apedemux", "mpegaudioparse"] {
            assert!(
                gst::ElementFactory::find(plugin).is_some(),
                "install GStreamer good runtime plugins: missing {plugin}"
            );
        }
        assert!(
            ["mpg123audiodec", "avdec_mp3", "avdec_mp3float"]
                .iter()
                .any(|name| gst::ElementFactory::find(name).is_some()),
            "install a GStreamer MP3 decoder (e.g. the libav runtime plugin)"
        );
        let fixture =
            std::env::temp_dir().join(format!("ferrous-output-tags-{}.mp3", std::process::id()));
        let test_path = fixture.as_path();
        let mut bytes = b"ID3\x04\0\0\0\0\0\0".to_vec();
        bytes.extend_from_slice(include_bytes!("../analysis/fixtures/seek-tone.mp3"));
        bytes.extend_from_slice(&crate::raw_audio::build_test_apev2_tag(
            &[("Title", "Synthetic fixture")],
            true,
        ));
        std::fs::write(test_path, bytes).unwrap();

        gst::init().unwrap();
        configure_raw_surround_decoding();

        let playbin = gst::ElementFactory::make("playbin3")
            .build()
            .expect("playbin3");
        configure_playbin_flags(&playbin);
        let flags = playbin.property_value("flags");
        let class = gst::glib::FlagsClass::with_type(flags.type_()).unwrap();
        assert!(class.is_set_by_nick(&flags, "audio"));
        assert!(!class.is_set_by_nick(&flags, "video"));
        assert!(!class.is_set_by_nick(&flags, "text"));
        install_raw_surround_source_probe(&playbin);
        let activation = SourceActivation::connect(&playbin);
        let set_state = |state| activation.set_state(&playbin, state);
        playbin.set_property("audio-sink", make_full_analysis_sink());
        let trace = PipelineTrace::new(&playbin);

        let _ = set_state(gst::State::Ready);
        let uri = file_uri(test_path).expect("file_uri");
        playbin.set_property("uri", &uri);
        set_state(gst::State::Playing).expect("set_state(Playing)");

        match wait_for_playing_or_error(&playbin, &trace, 5) {
            Ok(()) => {}
            Err(e) => {
                let _ = set_state(gst::State::Null);
                panic!("{e}");
            }
        }
        let _ = set_state(gst::State::Null);
        std::fs::remove_file(test_path).unwrap();
    }

    /// The gain tags of one stream that reached the output.
    #[derive(Debug, Default)]
    struct OutputStream {
        /// The tags it sent before its first buffer.
        tags: GainTags,
        buffers: usize,
    }

    /// Play `path` twice in a row, as Repeat-One does, through the output
    /// bin with `stage` to a fake sink, and tell what each stream sent the
    /// sink.
    fn play_twice_through_the_output(path: &Path, stage: &Arc<GainStage>) -> Vec<OutputStream> {
        play_twice_through(path, stage, |_| {})
    }

    /// [`play_twice_through_the_output`] with the sources the engine reads
    /// with, raw surround files filtered as the engine filters them, and
    /// the gain tags that `GStreamer` leaves out sent with the streams if
    /// `send_file_gain_tags`.
    fn play_twice_as_the_engine(
        path: &Path,
        stage: &Arc<GainStage>,
        send_file_gain_tags: bool,
    ) -> Vec<OutputStream> {
        play_twice_through(path, stage, |playbin| {
            configure_raw_surround_decoding();
            configure_playbin_flags(playbin);
            install_raw_surround_source_probe(playbin);
            if send_file_gain_tags {
                super::super::source_gain_tags::connect(playbin);
            }
        })
    }

    fn play_twice_through(
        path: &Path,
        stage: &Arc<GainStage>,
        configure: impl FnOnce(&gst::Element),
    ) -> Vec<OutputStream> {
        gst::init().unwrap();
        let (analysis_tx, _analysis_rx) = unbounded();
        let sink = gst::ElementFactory::make("fakesink")
            .property("sync", false)
            .build()
            .unwrap();
        let streams = Arc::new(Mutex::new(Vec::<OutputStream>::new()));
        let recorded = Arc::clone(&streams);
        sink.static_pad("sink").unwrap().add_probe(
            gst::PadProbeType::BUFFER | gst::PadProbeType::EVENT_DOWNSTREAM,
            move |_, info| {
                let mut streams = recorded.lock().unwrap();
                match &info.data {
                    Some(gst::PadProbeData::Event(event)) => match event.view() {
                        gst::EventView::StreamStart(_) => streams.push(OutputStream::default()),
                        gst::EventView::Tag(tag) => {
                            if let Some(stream) = streams.last_mut().filter(|s| s.buffers == 0) {
                                stream.tags.merge(GainTags::from_tag_list(tag.tag()));
                            }
                        }
                        _ => {}
                    },
                    Some(gst::PadProbeData::Buffer(_)) => {
                        if let Some(stream) = streams.last_mut() {
                            stream.buffers += 1;
                        }
                    }
                    _ => {}
                }
                gst::PadProbeReturn::Ok
            },
        );
        let output = build_audio_output_bin(analysis_tx, &Arc::default(), stage, &sink).unwrap();
        let playbin = gst::ElementFactory::make("playbin3").build().unwrap();
        let activation = SourceActivation::connect(&playbin);
        configure(&playbin);
        playbin.set_property("audio-sink", &output);
        let uri = file_uri(path).unwrap();
        playbin.set_property("uri", &uri);
        let again = std::sync::atomic::AtomicBool::new(true);
        let handover = Arc::clone(&activation);
        playbin.connect("about-to-finish", false, move |values| {
            if again.swap(false, Ordering::SeqCst) {
                let playbin = values[0].get::<gst::Element>().unwrap();
                handover.hand_over(|| playbin.set_property("uri", &uri));
            }
            None
        });
        activation.set_state(&playbin, gst::State::Playing).unwrap();
        let message = playbin.bus().unwrap().timed_pop_filtered(
            gst::ClockTime::from_seconds(30),
            &[gst::MessageType::Eos, gst::MessageType::Error],
        );
        activation.set_state(&playbin, gst::State::Null).unwrap();
        assert!(
            matches!(
                message.as_ref().map(|message| message.view()),
                Some(gst::MessageView::Eos(_))
            ),
            "{}: {message:?}",
            path.display()
        );
        let streams = std::mem::take(&mut *streams.lock().unwrap());
        streams
    }

    #[test]
    fn audio_formats_reach_the_output_on_both_plays() {
        let dir = std::env::temp_dir().join(format!("ferrous-formats-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        for &(name, bytes) in crate::audio_fixtures::TONES {
            let path = dir.join(name);
            std::fs::write(&path, bytes).unwrap();
            let streams = play_twice_as_the_engine(&path, &GainStage::new(), true);
            assert_eq!(streams.len(), 2, "{name}: {streams:?}");
            assert!(streams.iter().all(|s| s.buffers > 0), "{name}: {streams:?}");
        }
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// Each format's demuxer or decoder sends the file's gain tags with its
    /// stream, before its audio, and again when the same file plays again:
    /// what the gain stage applies, also for Repeat-One. WAV files are the
    /// exception, as `wavparse` leaves out their ID3 tags; the engine sends
    /// those itself (see
    /// `the_engine_sends_the_gain_tags_that_gstreamer_leaves_out_before_the_audio`).
    #[test]
    fn gain_tags_reach_the_output_before_the_audio_also_when_the_file_plays_again() {
        use crate::playback::gain_fixtures::{
            encode, replay_gain_items, wav_bytes, write_r128, write_tag, Encoding,
        };
        use lofty::tag::TagType;

        let dir = std::env::temp_dir().join(format!("ferrous-gain-tags-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let samples: Vec<i32> = (0..48_000)
            .map(|frame| (frame % 40) * 400 - 8_000)
            .collect();
        let wav = wav_bytes(48_000, 16, &samples);
        let items = replay_gain_items("-6.40 dB", "0.500000", "-3.00 dB", "0.600000");
        let all = GainTags {
            track_gain: Some(-6.4),
            track_peak: Some(0.5),
            album_gain: Some(-3.0),
            album_peak: Some(0.6),
        };
        let tagged = |name: &str, encoding: Encoding, tag_type: TagType| {
            let path = encode(&dir, name, &wav, encoding);
            write_tag(&path, tag_type, &items);
            path
        };
        let r128 = encode(&dir, "r128.opus", &wav, Encoding::Opus);
        write_r128(&r128, -1792, 256);
        let ape = dir.join("tagged.ape");
        std::fs::write(&ape, include_bytes!("../analysis/fixtures/tag-tone.ape")).unwrap();
        write_tag(&ape, TagType::Ape, &items);
        let cases = [
            (ape, all),
            (
                tagged("a.flac", Encoding::Flac, TagType::VorbisComments),
                all,
            ),
            (
                tagged("a.ogg", Encoding::Vorbis, TagType::VorbisComments),
                all,
            ),
            (
                tagged("a.opus", Encoding::Opus, TagType::VorbisComments),
                all,
            ),
            (
                r128,
                GainTags {
                    track_gain: Some(-2.0),
                    album_gain: Some(6.0),
                    ..GainTags::default()
                },
            ),
            (tagged("id3.mp3", Encoding::Mp3, TagType::Id3v2), all),
            (tagged("ape.mp3", Encoding::Mp3, TagType::Ape), all),
            (tagged("a.m4a", Encoding::M4a, TagType::Mp4Ilst), all),
            (
                tagged("a.wav", Encoding::Wav, TagType::Id3v2),
                GainTags::default(),
            ),
        ];
        for (path, expected) in cases {
            let stage = GainStage::new();
            stage.set_settings(super::super::ReplayGainSettings {
                mode: super::super::ReplayGainMode::Album,
                ..Default::default()
            });
            let streams = play_twice_through_the_output(&path, &stage);
            assert_eq!(streams.len(), 2, "{}: {streams:?}", path.display());
            for stream in &streams {
                assert!(stream.buffers > 0, "{}: {streams:?}", path.display());
                assert_eq!(stream.tags, expected, "{}", path.display());
            }
            let applied = stage.output().applied.unwrap();
            let expected_db = expected.album_gain.unwrap_or(0.0);
            assert!(
                (applied.gain_db - expected_db).abs() < 1e-9,
                "{}: {applied:?}",
                path.display()
            );
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The gain tags of a raw AC3 or DTS file, in its appended `APEv2` tag
    /// that the engine's source hides from the parser, and of a WAV file,
    /// in the ID3 chunk that `wavparse` skips, reach the output with the
    /// stream before its audio, and again when the file plays again, as
    /// Repeat-One plays it. Without `source_gain_tags` they don't.
    #[test]
    fn the_engine_sends_the_gain_tags_that_gstreamer_leaves_out_before_the_audio() {
        use crate::playback::gain_fixtures::Encoding;
        use crate::playback::gain_fixtures::{encode, replay_gain_items, wav_bytes, write_tag};
        use lofty::tag::TagType;

        gst::init().unwrap();
        for element in ["ac3parse", "dcaparse", "avdec_dca"] {
            assert!(
                gst::ElementFactory::find(element).is_some(),
                "install the GStreamer good and libav plugins: missing {element}"
            );
        }
        let dir =
            std::env::temp_dir().join(format!("ferrous-file-gain-tags-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let apev2 = crate::raw_audio::build_test_apev2_tag(
            &[
                ("Title", "Tone"),
                ("REPLAYGAIN_TRACK_GAIN", "-6.40 dB"),
                ("REPLAYGAIN_TRACK_PEAK", "0.500000"),
                ("REPLAYGAIN_ALBUM_GAIN", "-3.00 dB"),
                ("REPLAYGAIN_ALBUM_PEAK", "0.600000"),
            ],
            true,
        );
        let raw_surround = |name: &str, stream: &[u8]| {
            let path = dir.join(name);
            std::fs::write(&path, [stream, &apev2].concat()).unwrap();
            path
        };
        let samples: Vec<i32> = (0..48_000)
            .map(|frame| (frame % 40) * 400 - 8_000)
            .collect();
        let wav = encode(
            &dir,
            "a.wav",
            &wav_bytes(48_000, 16, &samples),
            Encoding::Wav,
        );
        write_tag(
            &wav,
            TagType::Id3v2,
            &replay_gain_items("-6.40 dB", "0.500000", "-3.00 dB", "0.600000"),
        );
        let all = GainTags {
            track_gain: Some(-6.4),
            track_peak: Some(0.5),
            album_gain: Some(-3.0),
            album_peak: Some(0.6),
        };
        let cases = [
            raw_surround("a.ac3", crate::raw_audio::TEST_AC3),
            raw_surround("a.dts", &crate::raw_audio::TEST_DTS.repeat(2)),
            wav,
        ];
        for path in cases {
            for send in [true, false] {
                let stage = GainStage::new();
                stage.set_settings(super::super::ReplayGainSettings {
                    mode: super::super::ReplayGainMode::Album,
                    untagged_db: -9.0,
                    ..Default::default()
                });
                let streams = play_twice_as_the_engine(&path, &stage, send);
                let what = format!("{}, sent: {send}", path.display());
                assert_eq!(streams.len(), 2, "{what}: {streams:?}");
                let expected = if send { all } else { GainTags::default() };
                for stream in &streams {
                    assert!(stream.buffers > 0, "{what}: {streams:?}");
                    assert_eq!(stream.tags, expected, "{what}");
                }
                let applied = stage.output().applied.unwrap();
                let expected_db = if send { -3.0 } else { -9.0 };
                assert!(
                    (applied.gain_db - expected_db).abs() < 1e-9,
                    "{what}: {applied:?}"
                );
            }
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}

/// Engine tests against a real playbin3 with generated fixtures. A
/// clock-synchronized `fakesink` replaces the audio device, so the tests
/// run in real time.
#[cfg(all(test, feature = "gst"))]
mod engine_tests {
    use std::sync::atomic::AtomicUsize;

    use super::*;
    use crate::playback::file_source::test_support::{
        hold_reads, reader_runs, readers_started, Hold,
    };
    use crate::playback::pipeline_trace::PipelineTrace;
    use crate::playback::source_activation::race::{
        race_type_finding_with_activation, ActivationRace,
    };
    use crate::playback::PathRenames;
    use crate::raw_audio::{
        ac3_frame_is_damaged, record_decoder_input, with_damaged_frames, with_dynamic_range,
        COMPRESSING_DYNRNG, SEAMED_FRAME, TEST_AC3_FRAMES,
    };

    const TIMEOUT: Duration = Duration::from_secs(10);
    const WAV_RATE: u32 = 8_000;
    /// The loudest sample of the WAV fixtures, as a fraction of full scale.
    const WAV_PEAK: f64 = 8_000.0 / 32_768.0;

    struct Fixtures {
        dir: PathBuf,
    }

    impl Fixtures {
        fn new(tag: &str) -> Self {
            let dir =
                std::env::temp_dir().join(format!("ferrous-gapless-{tag}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&dir);
            std::fs::create_dir_all(&dir).unwrap();
            Self { dir }
        }

        /// 16-bit mono PCM WAV of `millis` milliseconds. Tracks that start a
        /// pipeline run last at least 4 s, longer than the pipeline reads
        /// ahead, so the run has started when about-to-finish hands over the
        /// successor. A shorter one is handed over while the pipeline still
        /// changes state. That once deadlocked uridecodebin3; the engine now
        /// orders its state changes against the handover and the input
        /// switch (see `InputSwitches`), and the tests of that ordering
        /// force it on purpose.
        fn wav(&self, name: &str, millis: u32) -> PathBuf {
            self.wav_at(name, millis, WAV_RATE)
        }

        /// 16-bit mono PCM WAV of `millis` milliseconds at `rate` Hz. The
        /// parser reads it in blocks of 4 KiB, so a higher rate makes the
        /// buffers the output receives shorter.
        fn wav_at(&self, name: &str, millis: u32, rate: u32) -> PathBuf {
            self.wav_of(name, millis, rate, 1)
        }

        /// Like [`Self::wav_at`], with the same audio on `channels` channels.
        fn wav_of(&self, name: &str, millis: u32, rate: u32, channels: u16) -> PathBuf {
            let path = self.dir.join(name);
            std::fs::write(&path, wav_bytes(rate, channels, &sawtooth(rate, millis))).unwrap();
            path
        }

        /// A file of noise that no element can parse.
        fn corrupt(&self, name: &str) -> PathBuf {
            let mut state = 0x2545_f491_u32;
            let bytes: Vec<u8> = (0..32_768)
                .map(|_| {
                    state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                    state.to_be_bytes()[0]
                })
                .collect();
            let path = self.dir.join(name);
            std::fs::write(&path, bytes).unwrap();
            path
        }

        /// MPEG-1 Layer III without a Xing header: 2 s of 32 kbit/s frames,
        /// then 3 s of 320 kbit/s frames. The parser first estimates the
        /// duration from the low bitrate and refines it while reading.
        fn vbr_mp3(&self, name: &str) -> PathBuf {
            let frame = |bitrate_index: u8, bitrate: usize| {
                let mut frame = vec![0xFF, 0xFB, bitrate_index << 4, 0xC0];
                // Zeroed side information decodes as silence.
                frame.resize(144 * bitrate / 44_100, 0);
                frame
            };
            let mut bytes = Vec::new();
            for _ in 0..VBR_LOW_FRAMES {
                bytes.extend(frame(1, 32_000));
            }
            for _ in 0..VBR_HIGH_FRAMES {
                bytes.extend(frame(14, 320_000));
            }
            let path = self.dir.join(name);
            std::fs::write(&path, bytes).unwrap();
            path
        }

        /// About 1 s of a raw AC3 tone, which starts with a silence hold.
        fn ac3(&self, name: &str) -> PathBuf {
            let path = self.dir.join(name);
            std::fs::write(&path, crate::raw_audio::TEST_AC3).unwrap();
            path
        }
    }

    impl Fixtures {
        /// About 2 s of a 44.1 kHz mono DTS tone, as ripped from a DTS-CD:
        /// a WAV header that tells 16-bit stereo PCM, and the DTS stream in
        /// 14-bit words.
        fn dts_cd(&self, name: &str) -> PathBuf {
            let path = self.dir.join(name);
            let stream = crate::raw_audio::TEST_DTS_44K.repeat(4);
            std::fs::write(&path, crate::raw_audio::ripped_dts_cd_bytes(&stream).0).unwrap();
            path
        }

        /// `seconds` of a raw AC3 tone whose every block carries a dynamic
        /// range word that would turn it down by 12 dB.
        fn compressed_ac3(&self, name: &str, seconds: usize) -> PathBuf {
            let path = self.dir.join(name);
            let stream = crate::raw_audio::TEST_AC3.repeat(seconds);
            std::fs::write(&path, with_dynamic_range(&stream, COMPRESSING_DYNRNG)).unwrap();
            path
        }

        /// About 4 s of a raw AC3 tone with one damaged frame in each second.
        fn damaged_ac3(&self, name: &str) -> PathBuf {
            let frames = TEST_AC3_FRAMES;
            let damaged = [0, 1, 2, 3].map(|second| second * frames + SEAMED_FRAME);
            let path = self.dir.join(name);
            let stream = with_damaged_frames(&crate::raw_audio::TEST_AC3.repeat(4), &damaged);
            std::fs::write(&path, stream).unwrap();
            path
        }
    }

    impl Fixtures {
        /// MPEG-1 Layer III at 48 kHz without a Xing header, silent but for
        /// the tone of `seek-tone.mp3` from `MARKER_AT` on: 24 s of 32
        /// kbit/s frames, then 320 kbit/s frames. A seek that estimates
        /// its target from the bitrate lands seconds from it. (The parser
        /// seeks accurately anyway to a target less than 20 s after the
        /// audio it has read.)
        fn marked_mp3(&self, name: &str) -> PathBuf {
            let silent = |bitrate_index: u8, bitrate: usize| {
                let mut frame = vec![0xFF, 0xFB, (bitrate_index << 4) | 0x04, 0xC0];
                // Zeroed side information decodes as silence.
                frame.resize(144 * bitrate / 48_000, 0);
                frame
            };
            let mut bytes = Vec::new();
            for _ in 0..1_000 {
                bytes.extend(silent(1, 32_000));
            }
            for _ in 0..250 {
                bytes.extend(silent(14, 320_000));
            }
            bytes.extend(tone_frames());
            for _ in 0..100 {
                bytes.extend(silent(14, 320_000));
            }
            let path = self.dir.join(name);
            std::fs::write(&path, bytes).unwrap();
            path
        }

        /// Silent 48 kHz MP3 of `millis` milliseconds, in frames of 24 ms.
        /// `parsebin` plugs a parser for it, which finds the caps once it
        /// reads.
        fn mp3(&self, name: &str, millis: usize) -> PathBuf {
            // 320 kbit/s; zeroed side information decodes as silence.
            let mut frame = vec![0xFF, 0xFB, 0xE4, 0xC0];
            frame.resize(960, 0);
            let path = self.dir.join(name);
            std::fs::write(&path, frame.repeat(millis / 24)).unwrap();
            path
        }
    }

    /// The samples of the WAV fixtures: a sawtooth of `millis` milliseconds
    /// at `rate` Hz.
    fn sawtooth(rate: u32, millis: u32) -> Vec<i16> {
        (0..rate * millis / 1_000)
            .map(|frame| i16::try_from(frame % 40).unwrap() * 400 - 8_000)
            .collect()
    }

    /// A 16-bit PCM WAV file of the mono `samples` at `rate` Hz, the same on
    /// each of `channels` channels.
    fn wav_bytes(rate: u32, channels: u16, samples: &[i16]) -> Vec<u8> {
        let frame_size = 2 * u32::from(channels);
        let data_len = u32::try_from(samples.len()).unwrap() * frame_size;
        let mut bytes = Vec::new();
        bytes.extend_from_slice(b"RIFF");
        bytes.extend_from_slice(&(36 + data_len).to_le_bytes());
        bytes.extend_from_slice(b"WAVEfmt ");
        bytes.extend_from_slice(&16u32.to_le_bytes());
        bytes.extend_from_slice(&1u16.to_le_bytes());
        bytes.extend_from_slice(&channels.to_le_bytes());
        bytes.extend_from_slice(&rate.to_le_bytes());
        bytes.extend_from_slice(&(rate * frame_size).to_le_bytes());
        bytes.extend_from_slice(&(2 * channels).to_le_bytes());
        bytes.extend_from_slice(&16u16.to_le_bytes());
        bytes.extend_from_slice(b"data");
        bytes.extend_from_slice(&data_len.to_le_bytes());
        for sample in samples {
            for _ in 0..channels {
                bytes.extend_from_slice(&sample.to_le_bytes());
            }
        }
        bytes
    }

    impl Fixtures {
        /// FLAC without a seek table of the mono `samples` at `rate` Hz.
        fn flac_of(&self, name: &str, rate: u32, samples: &[i16]) -> PathBuf {
            let wav = self.dir.join(format!("{name}.wav"));
            std::fs::write(&wav, wav_bytes(rate, 1, samples)).unwrap();
            let path = self.dir.join(name);
            gst::init().unwrap();
            let pipeline = gst::parse::launch(&format!(
                "filesrc location=\"{}\" ! wavparse ! audioconvert ! flacenc seekpoints=0 \
                 ! filesink location=\"{}\"",
                wav.display(),
                path.display()
            ))
            .expect("FLAC encoder pipeline");
            pipeline.set_state(gst::State::Playing).unwrap();
            let message = pipeline.bus().unwrap().timed_pop_filtered(
                gst::ClockTime::from_seconds(30),
                &[gst::MessageType::Eos, gst::MessageType::Error],
            );
            pipeline.set_state(gst::State::Null).unwrap();
            assert!(
                matches!(
                    message.as_ref().map(|message| message.view()),
                    Some(gst::MessageView::Eos(_))
                ),
                "{message:?}"
            );
            std::fs::remove_file(wav).unwrap();
            path
        }

        /// The sawtooth of [`Self::wav`] at 48 kHz as FLAC without a seek
        /// table. (At the rate of the WAV fixtures, a FLAC frame would last
        /// over half a second.)
        fn flac(&self, name: &str, millis: u32) -> PathBuf {
            self.flac_of(name, 48_000, &sawtooth(48_000, millis))
        }

        /// [`Self::flac`] at `stem`.flac when `flac`, else [`Self::wav`] at
        /// `stem`.wav.
        fn wav_or_flac(&self, flac: bool, stem: &str, millis: u32) -> PathBuf {
            if flac {
                self.flac(&format!("{stem}.flac"), millis)
            } else {
                self.wav(&format!("{stem}.wav"), millis)
            }
        }

        /// [`MARKED_FLAC_LENGTH_SECONDS`] of quiet noise at
        /// [`MARKED_FLAC_RATE`] Hz as FLAC
        /// without a seek table, with one click at [`MARKED_FLAC_CLICK`].
        /// The noise does not compress, so reading up to a time reads a
        /// share of the file in proportion.
        fn marked_flac(&self, name: &str) -> PathBuf {
            let mut state = 0x1234_5678_u32;
            let mut samples: Vec<i16> = (0..MARKED_FLAC_RATE * MARKED_FLAC_LENGTH_SECONDS)
                .map(|_| {
                    state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                    i16::from_be_bytes([state.to_be_bytes()[0], state.to_be_bytes()[1]]) / 16
                })
                .collect();
            samples[usize::try_from(MARKED_FLAC_CLICK_FRAME).unwrap()] = 30_000;
            self.flac_of(name, MARKED_FLAC_RATE, &samples)
        }
    }

    const MARKED_FLAC_LENGTH_SECONDS: u32 = 120;
    /// Enough for a file of several megabytes, of which the parser reads
    /// some 64 KiB wherever it looks.
    const MARKED_FLAC_RATE: u32 = 48_000;
    /// The frame of the click of `marked_flac`, at 100.3 s.
    const MARKED_FLAC_CLICK_FRAME: u64 = 4_814_400;
    const MARKED_FLAC_CLICK: Duration = Duration::from_millis(100_300);

    /// Count the bytes that the elements made by `factory` in `playbin`
    /// receive, pushed or pulled.
    fn count_received_bytes(playbin: &gst::Element, factory: &'static str) -> Arc<AtomicU64> {
        let bytes = Arc::new(AtomicU64::new(0));
        let counted = Arc::clone(&bytes);
        playbin.connect("deep-element-added", false, move |values| {
            let element = values.get(2)?.get::<gst::Element>().ok()?;
            if element.factory().is_some_and(|f| f.name() == factory) {
                let counted = Arc::clone(&counted);
                element
                    .static_pad("sink")?
                    .add_probe(gst::PadProbeType::BUFFER, move |_, info| {
                        if let Some(gst::PadProbeData::Buffer(ref buffer)) = info.data {
                            counted.fetch_add(buffer.size() as u64, Ordering::Relaxed);
                        }
                        gst::PadProbeReturn::Ok
                    });
            }
            None
        });
        bytes
    }

    /// Record the flags and start of every seek that the elements made by
    /// `factory` in `playbin` receive.
    fn record_seeks(
        playbin: &gst::Element,
        factory: &'static str,
    ) -> Arc<Mutex<Vec<(gst::SeekFlags, Duration)>>> {
        let seeks = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&seeks);
        playbin.connect("deep-element-added", false, move |values| {
            let element = values.get(2)?.get::<gst::Element>().ok()?;
            if element.factory().is_some_and(|f| f.name() == factory) {
                let recorded = Arc::clone(&recorded);
                element.static_pad("src")?.add_probe(
                    gst::PadProbeType::EVENT_UPSTREAM,
                    move |_, info| {
                        if let Some(gst::EventView::Seek(seek)) =
                            info.event().map(|event| event.view())
                        {
                            let (_, flags, _, start, _, _) = seek.get();
                            if let gst::GenericFormattedValue::Time(Some(start)) = start {
                                recorded
                                    .lock()
                                    .unwrap()
                                    .push((flags, Duration::from_nanos(start.nseconds())));
                            }
                        }
                        gst::PadProbeReturn::Ok
                    },
                );
            }
            None
        });
        seeks
    }

    /// A buffer that the output rendered.
    #[derive(Debug, Clone, Copy)]
    struct Rendered {
        stream_time: Duration,
        /// The stream time of its first sample louder than half of full
        /// scale.
        loud_at: Option<Duration>,
    }

    /// Record every buffer that the output of `playbin` renders, which
    /// leaves out a buffer it prerolls with and never plays.
    fn record_rendered(playbin: &gst::Element) -> Arc<Mutex<Vec<Rendered>>> {
        let rendered = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&rendered);
        let sink = output_sink_pad(playbin).parent_element().unwrap();
        sink.set_property("signal-handoffs", true);
        sink.connect("handoff", false, move |values| {
            let buffer = values.get(1)?.get::<gst::Buffer>().ok()?;
            let pad = values.get(2)?.get::<gst::Pad>().ok()?;
            let caps = pad.current_caps()?;
            let structure = caps.structure(0)?;
            let rate = u64::try_from(structure.get::<i32>("rate").ok()?).ok()?;
            let channels = usize::try_from(structure.get::<i32>("channels").ok()?).ok()?;
            let format = structure.get::<String>("format").ok()?;
            let stream_time = pad
                .sticky_event::<gst::event::Segment>(0)?
                .segment()
                .downcast_ref::<gst::ClockTime>()?
                .to_stream_time(buffer.pts()?)?;
            let stream_time = Duration::from_nanos(stream_time.nseconds());
            let map = buffer.map_readable().ok()?;
            let loud_at = sample_levels(&format, &map)
                .position(|level| level > 0.5)
                .map(|sample| {
                    stream_time
                        + Duration::from_nanos((sample / channels) as u64 * 1_000_000_000 / rate)
                });
            recorded.lock().ok()?.push(Rendered {
                stream_time,
                loud_at,
            });
            None
        });
        rendered
    }
    const MARKER_AT: Duration = Duration::from_secs(30);

    /// The audio frames of `seek-tone.mp3`, a 48 kHz mono tone, without its
    /// tags and its silent Info frame.
    fn tone_frames() -> Vec<u8> {
        const KBITS: [usize; 15] = [
            0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320,
        ];
        let bytes = include_bytes!("../analysis/fixtures/seek-tone.mp3");
        let tag_size = (bytes[6..10])
            .iter()
            .fold(0, |size, byte| (size << 7) | usize::from(*byte));
        let mut offset = 10 + tag_size;
        let mut frames = Vec::new();
        while offset + 4 <= bytes.len() && bytes[offset] == 0xFF && bytes[offset + 1] == 0xFB {
            assert_eq!(bytes[offset + 2] & 0x0C, 0x04, "48 kHz frames");
            let bitrate = KBITS[usize::from(bytes[offset + 2] >> 4)] * 1_000;
            let padding = usize::from((bytes[offset + 2] >> 1) & 1);
            let size = 144 * bitrate / 48_000 + padding;
            frames.push(&bytes[offset..offset + size]);
            offset += size;
        }
        assert!(frames.len() > 20, "{} frames", frames.len());
        frames[1..].concat()
    }

    /// The sink pad of the fake output that `playbin` plays to.
    fn output_sink_pad(playbin: &gst::Element) -> gst::Pad {
        let output = playbin
            .property::<gst::Element>("audio-sink")
            .downcast::<gst::Bin>()
            .unwrap();
        let sink = output
            .iterate_elements()
            .into_iter()
            .filter_map(Result::ok)
            .find(|element| {
                element.is::<late_sink::LateSink>()
                    || element
                        .factory()
                        .is_some_and(|factory| factory.name() == "fakesink")
            })
            .expect("fake output");
        sink.static_pad("sink").unwrap()
    }

    /// Holds every buffer before the output until it is released, so the
    /// pipeline can neither preroll nor land a seek it is given.
    struct OutputHold {
        pad: gst::Pad,
        probe: Option<gst::PadProbeId>,
    }

    impl OutputHold {
        fn new(playbin: &gst::Element) -> Self {
            let pad = output_sink_pad(playbin);
            let probe = pad.add_probe(
                gst::PadProbeType::BLOCK | gst::PadProbeType::BUFFER,
                |_, _| gst::PadProbeReturn::Ok,
            );
            assert!(probe.is_some());
            Self { pad, probe }
        }

        fn release(&mut self) {
            if let Some(probe) = self.probe.take() {
                self.pad.remove_probe(probe);
            }
        }
    }

    impl Drop for OutputHold {
        fn drop(&mut self) {
            self.release();
        }
    }

    /// A buffer that reached the output.
    #[derive(Debug, Clone, Copy)]
    struct OutputBuffer {
        stream_time: Duration,
        /// The loudest sample, as a fraction of full scale.
        peak: f64,
    }

    /// Call `observe` with every buffer that reaches the output of
    /// `playbin`.
    fn observe_output(
        playbin: &gst::Element,
        observe: impl Fn(OutputBuffer) + Send + Sync + 'static,
    ) {
        let pad = output_sink_pad(playbin);
        pad.add_probe(gst::PadProbeType::BUFFER, move |pad, info| {
            let Some(gst::PadProbeData::Buffer(ref buffer)) = info.data else {
                return gst::PadProbeReturn::Ok;
            };
            let format = pad
                .current_caps()
                .and_then(|caps| caps.structure(0)?.get::<String>("format").ok())
                .unwrap_or_default();
            let Ok(map) = buffer.map_readable() else {
                return gst::PadProbeReturn::Ok;
            };
            let peak = sample_levels(&format, &map).fold(0.0, f64::max);
            let stream_time = pad
                .sticky_event::<gst::event::Segment>(0)
                .and_then(|segment| {
                    segment
                        .segment()
                        .downcast_ref::<gst::ClockTime>()?
                        .to_stream_time(buffer.pts()?)
                });
            if let Some(time) = stream_time {
                observe(OutputBuffer {
                    stream_time: Duration::from_nanos(time.nseconds()),
                    peak,
                });
            }
            gst::PadProbeReturn::Ok
        });
    }

    /// The level of each sample of `data` in `format`, as a fraction of
    /// full scale.
    fn sample_levels<'a>(format: &str, data: &'a [u8]) -> Box<dyn Iterator<Item = f64> + 'a> {
        match format {
            "S16LE" => Box::new(data.chunks_exact(2).map(|sample| {
                f64::from(i16::from_le_bytes([sample[0], sample[1]]).unsigned_abs()) / 32_768.0
            })),
            "S32LE" => Box::new(data.chunks_exact(4).map(|sample| {
                f64::from(i32::from_le_bytes(sample.try_into().unwrap()).unsigned_abs())
                    / 2_147_483_648.0
            })),
            "F32LE" => Box::new(
                data.chunks_exact(4)
                    .map(|sample| f64::from(f32::from_le_bytes(sample.try_into().unwrap()).abs())),
            ),
            "F64LE" => Box::new(
                data.chunks_exact(8)
                    .map(|sample| f64::from_le_bytes(sample.try_into().unwrap()).abs()),
            ),
            other => panic!("unexpected sample format {other:?}"),
        }
    }

    /// The loudest sample of each channel of a buffer of 16-bit audio.
    fn channel_peaks(frames: &[u8], channels: usize) -> Vec<i32> {
        let mut peaks = vec![0; channels];
        for frame in frames.chunks_exact(channels * 2) {
            for (peak, sample) in peaks.iter_mut().zip(frame.chunks_exact(2)) {
                let sample = i16::from_le_bytes([sample[0], sample[1]]);
                *peak = (*peak).max(i32::from(sample).abs());
            }
        }
        peaks
    }

    /// Record the peaks of each channel of every buffer that reaches the
    /// output.
    fn record_channel_peaks(playbin: &gst::Element) -> Arc<Mutex<Vec<Vec<i32>>>> {
        let buffers = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&buffers);
        output_sink_pad(playbin).add_probe(gst::PadProbeType::BUFFER, move |pad, info| {
            let Some(gst::PadProbeData::Buffer(ref buffer)) = info.data else {
                return gst::PadProbeReturn::Ok;
            };
            let caps = pad.current_caps().unwrap();
            let structure = caps.structure(0).unwrap();
            assert_eq!(structure.get::<&str>("format").unwrap(), "S16LE");
            let channels = usize::try_from(structure.get::<i32>("channels").unwrap()).unwrap();
            let map = buffer.map_readable().unwrap();
            recorded.lock().unwrap().push(channel_peaks(&map, channels));
            gst::PadProbeReturn::Ok
        });
        buffers
    }

    /// What reached the output: the channels and rate it last had, and the
    /// samples of its first channel.
    #[derive(Debug, Default)]
    struct FirstChannel {
        format: Option<(i32, i32)>,
        samples: Vec<f32>,
    }

    /// Record the first channel of every buffer that reaches the output.
    fn record_first_channel(playbin: &gst::Element) -> Arc<Mutex<FirstChannel>> {
        let output = Arc::new(Mutex::new(FirstChannel::default()));
        let recorded = Arc::clone(&output);
        output_sink_pad(playbin).add_probe(gst::PadProbeType::BUFFER, move |pad, info| {
            let Some(gst::PadProbeData::Buffer(ref buffer)) = info.data else {
                return gst::PadProbeReturn::Ok;
            };
            let caps = pad.current_caps().unwrap();
            let structure = caps.structure(0).unwrap();
            let channels = structure.get::<i32>("channels").unwrap();
            let rate = structure.get::<i32>("rate").unwrap();
            let format = structure.get::<&str>("format").unwrap();
            let map = buffer.map_readable().unwrap();
            let frame_len = usize::try_from(channels).unwrap()
                * match format {
                    "S16LE" => 2,
                    "F32LE" => 4,
                    other => panic!("unexpected sample format {other:?}"),
                };
            let mut output = recorded.lock().unwrap();
            output.format = Some((channels, rate));
            output
                .samples
                .extend(map.chunks_exact(frame_len).map(|frame| match format {
                    "S16LE" => f32::from(i16::from_le_bytes([frame[0], frame[1]])) / 32_768.0,
                    _ => f32::from_le_bytes([frame[0], frame[1], frame[2], frame[3]]),
                }));
            gst::PadProbeReturn::Ok
        });
        output
    }

    /// Record the stream time at which the output first carries sound
    /// louder than a tenth of full scale.
    fn listen_for_sound(playbin: &gst::Element) -> Arc<Mutex<Option<Duration>>> {
        let heard = Arc::new(Mutex::new(None));
        let recorded = Arc::clone(&heard);
        observe_output(playbin, move |buffer| {
            if let (true, Ok(mut heard)) = (buffer.peak > 0.1, recorded.lock()) {
                heard.get_or_insert(buffer.stream_time);
            }
        });
        heard
    }

    /// A sink that, as autoaudiosink does, makes the sink it plays to only
    /// as it leaves Null, and drops it again as it returns there: a
    /// fakeaudiosink. Until then, the output has no element that controls
    /// the volume of its stream.
    mod late_sink {
        use gstreamer as gst;
        use gstreamer::glib;
        use gstreamer::prelude::*;
        use gstreamer::subclass::prelude::*;
        use std::sync::Mutex;

        #[derive(Default)]
        pub struct LateSinkImp {
            sink: Mutex<Option<gst::Element>>,
        }

        #[glib::object_subclass]
        impl ObjectSubclass for LateSinkImp {
            const NAME: &'static str = "FerrousTestLateSink";
            type Type = LateSink;
            type ParentType = gst::Bin;
        }

        impl ObjectImpl for LateSinkImp {
            fn constructed(&self) {
                self.parent_constructed();
                let ghost = gst::GhostPad::builder(gst::PadDirection::Sink)
                    .name("sink")
                    .build();
                self.obj().add_pad(&ghost).unwrap();
                self.obj().set_element_flags(gst::ElementFlags::SINK);
            }
        }

        impl GstObjectImpl for LateSinkImp {}

        impl ElementImpl for LateSinkImp {
            fn change_state(
                &self,
                transition: gst::StateChange,
            ) -> Result<gst::StateChangeSuccess, gst::StateChangeError> {
                let ghost = self
                    .obj()
                    .static_pad("sink")
                    .and_downcast::<gst::GhostPad>()
                    .unwrap();
                if transition == gst::StateChange::NullToReady {
                    let sink = gst::ElementFactory::make("fakeaudiosink")
                        .property("sync", true)
                        .build()
                        .map_err(|_| gst::StateChangeError)?;
                    self.obj().add(&sink).map_err(|_| gst::StateChangeError)?;
                    ghost
                        .set_target(sink.static_pad("sink").as_ref())
                        .map_err(|_| gst::StateChangeError)?;
                    *self.sink.lock().unwrap() = Some(sink);
                }
                let changed = self.parent_change_state(transition)?;
                if transition == gst::StateChange::ReadyToNull {
                    let _ = ghost.set_target(None::<&gst::Pad>);
                    if let Some(sink) = self.sink.lock().unwrap().take() {
                        let _ = sink.set_state(gst::State::Null);
                        let _ = self.obj().remove(&sink);
                    }
                }
                Ok(changed)
            }
        }

        impl BinImpl for LateSinkImp {}

        glib::wrapper! {
            pub struct LateSink(ObjectSubclass<LateSinkImp>)
                @extends gst::Bin, gst::Element, gst::Object;
        }
    }

    /// An output that applies the volume as it renders, as pulsesink does
    /// through the sound server, and that picks its sink as autoaudiosink
    /// does: a fakeaudiosink, which controls the volume of its stream, so
    /// playsink gives it the volume and adds no volume element, made as the
    /// output leaves Null. `record_rendered_at_volume` applies the volume
    /// and mute it has to each buffer as it renders it.
    fn volume_applying_output() -> anyhow::Result<gst::Element> {
        Ok(gst::glib::Object::new::<late_sink::LateSink>().upcast())
    }

    /// Record every buffer that the output of `volume_applying_output`
    /// renders, at the level it plays it: its peak at the output's volume
    /// as it renders, which reaches the buffer the paused output holds, as
    /// a sound server's stream volume does. A buffer it prerolls with and
    /// never plays is left out.
    fn record_rendered_at_volume(playbin: &gst::Element) -> Arc<Mutex<Vec<OutputBuffer>>> {
        let buffers = Arc::new(Mutex::new(Vec::new()));
        let output = playbin
            .property::<gst::Element>("audio-sink")
            .downcast::<gst::Bin>()
            .unwrap();
        // Each run makes its own sink.
        let recorded = Arc::clone(&buffers);
        output.connect_deep_element_added(move |_, _, element| {
            if element
                .factory()
                .is_some_and(|factory| factory.name() == "fakeaudiosink")
            {
                record_renders_at_volume(element, Arc::clone(&recorded));
            }
        });
        buffers
    }

    /// Record every buffer that `sink`, a fakeaudiosink, renders, into
    /// `recorded`, at its volume as it renders it.
    fn record_renders_at_volume(sink: &gst::Element, recorded: Arc<Mutex<Vec<OutputBuffer>>>) {
        sink.set_property("signal-handoffs", true);
        sink.connect("handoff", false, move |values| {
            let sink = values.first()?.get::<gst::Element>().ok()?;
            let buffer = values.get(1)?.get::<gst::Buffer>().ok()?;
            let pad = values.get(2)?.get::<gst::Pad>().ok()?;
            let gain = if sink.property::<bool>("mute") {
                0.0
            } else {
                sink.property::<f64>("volume")
            };
            let format = pad
                .current_caps()?
                .structure(0)?
                .get::<String>("format")
                .ok()?;
            let stream_time = pad
                .sticky_event::<gst::event::Segment>(0)?
                .segment()
                .downcast_ref::<gst::ClockTime>()?
                .to_stream_time(buffer.pts()?)?;
            let map = buffer.map_readable().ok()?;
            let peak = sample_levels(&format, &map).fold(0.0, f64::max) * gain;
            recorded.lock().ok()?.push(OutputBuffer {
                stream_time: Duration::from_nanos(stream_time.nseconds()),
                peak,
            });
            None
        });
    }

    /// The sink that the current run of an output made by
    /// `volume_applying_output` plays to.
    fn stream_sink(playbin: &gst::Element) -> gst::Element {
        playbin
            .clone()
            .downcast::<gst::Bin>()
            .unwrap()
            .iterate_recurse()
            .into_iter()
            .filter_map(Result::ok)
            .find(|element| {
                element
                    .factory()
                    .is_some_and(|factory| factory.name() == "fakeaudiosink")
            })
            .expect("the output's sink")
    }

    /// Change the stream of `sink` as another program does through the
    /// sound server, such as Plasma's per-app volume slider: the sink tells
    /// of it on a thread of its own, not the engine's.
    fn change_stream_elsewhere(sink: &gst::Element, change: impl FnOnce(&gst::Element) + Send) {
        std::thread::scope(|scope| {
            scope.spawn(|| change(sink));
        });
    }

    /// The linear gain of a stream that the sound server, and Plasma, show
    /// at volume `level`.
    fn server_gain(level: f64) -> f64 {
        gstreamer_audio::StreamVolume::convert_volume(
            gstreamer_audio::StreamVolumeFormat::Cubic,
            gstreamer_audio::StreamVolumeFormat::Linear,
            level,
        )
    }

    /// The thread that `echo_stream_changes` notifies on.
    const STREAM_ECHO_THREAD: &str = "ferrous-test-stream-echo";

    /// Have each sink of the output of `playbin` notify its volume and mute
    /// again on another thread after every change, as pulsesink does once
    /// the sound server has told it that its stream changed, which the
    /// server does for the engine's own writes too.
    fn echo_stream_changes(playbin: &gst::Element) {
        let output = playbin
            .property::<gst::Element>("audio-sink")
            .downcast::<gst::Bin>()
            .unwrap();
        echo_stream_changes_of(&output);
    }

    /// Have each fakeaudiosink that `output` gets from now on echo the
    /// changes of its stream; see `echo_stream_changes`. A change of a sink
    /// below Paused is not echoed: playsink sets a new sink up there,
    /// before it has a stream the server could tell of, giving it the
    /// volume and after that the mute. It takes a `notify::mute` in
    /// between for a mute set on the sink, which it then writes back in
    /// place of its own: the next stream lost a mute set elsewhere to such
    /// an echo (#610). What pulsesink tells of a stream as it starts is
    /// left out with it; the writes to a stream that plays are echoed.
    fn echo_stream_changes_of(output: &gst::Bin) {
        let (echo_tx, echo_rx) = unbounded::<gst::glib::WeakRef<gst::Element>>();
        std::thread::Builder::new()
            .name(STREAM_ECHO_THREAD.to_string())
            .spawn(move || {
                while let Ok(sink) = echo_rx.recv() {
                    if let Some(sink) = sink.upgrade() {
                        sink.notify("volume");
                        sink.notify("mute");
                    }
                }
            })
            .unwrap();
        output.connect_deep_element_added(move |_, _, element| {
            if element
                .factory()
                .is_none_or(|factory| factory.name() != "fakeaudiosink")
            {
                return;
            }
            for property in ["notify::volume", "notify::mute"] {
                let echo_tx = echo_tx.clone();
                element.connect(property, false, move |values| {
                    if std::thread::current().name() != Some(STREAM_ECHO_THREAD) {
                        let sink = values.first()?.get::<gst::Element>().ok()?;
                        if sink.current_state() >= gst::State::Paused {
                            let _ = echo_tx.send(sink.downgrade());
                        }
                    }
                    None
                });
            }
        });
    }

    /// The output a test plays to.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum TestOutput {
        /// A fakesink, which does not control the stream volume, so
        /// playsink applies the volume before it.
        Fake,
        /// See `volume_applying_output`.
        AppliesVolume,
    }

    /// Tests of `$on` on each [`TestOutput`], one for each so that they run
    /// in parallel, in a module named `$name`.
    macro_rules! test_on_each_output {
        ($name:ident, $on:ident) => {
            mod $name {
                #[test]
                fn on_a_fake_sink() {
                    super::$on(super::TestOutput::Fake);
                }

                #[test]
                fn on_an_output_that_applies_the_volume() {
                    super::$on(super::TestOutput::AppliesVolume);
                }
            }
        };
    }

    impl TestOutput {
        const ALL: [Self; 2] = [Self::Fake, Self::AppliesVolume];

        fn build(self) -> fn() -> anyhow::Result<gst::Element> {
            match self {
                Self::Fake => fake_output,
                Self::AppliesVolume => volume_applying_output,
            }
        }

        /// Record the buffers that the output of `playbin` plays.
        fn record(self, playbin: &gst::Element) -> Arc<Mutex<Vec<OutputBuffer>>> {
            match self {
                Self::Fake => record_output(playbin),
                Self::AppliesVolume => record_rendered_at_volume(playbin),
            }
        }
    }

    /// Start an engine on `output`, and record the buffers it plays.
    fn start_recording(output: TestOutput) -> (Engine, Arc<Mutex<Vec<OutputBuffer>>>) {
        let engine = Engine::start_with_output(output.build());
        let buffers = output.record(&engine.playbin);
        (engine, buffers)
    }

    /// Record every buffer that reaches the output.
    fn record_output(playbin: &gst::Element) -> Arc<Mutex<Vec<OutputBuffer>>> {
        let buffers = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&buffers);
        observe_output(playbin, move |buffer| {
            if let Ok(mut buffers) = recorded.lock() {
                buffers.push(buffer);
            }
        });
        buffers
    }

    impl Drop for Fixtures {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }

    const VBR_LOW_FRAMES: u32 = 77;
    const VBR_HIGH_FRAMES: u32 = 115;

    fn vbr_duration() -> Duration {
        Duration::from_nanos(
            u64::from(VBR_LOW_FRAMES + VBR_HIGH_FRAMES) * 1_152 * 1_000_000_000 / 44_100,
        )
    }

    fn fake_output() -> anyhow::Result<gst::Element> {
        Ok(gst::ElementFactory::make("fakesink")
            .property("sync", true)
            .build()?)
    }

    /// Records what the pipeline of a test does, to report it with the
    /// engine's state when a wait times out.
    struct Trace {
        pipeline: PipelineTrace,
        queue: Arc<Mutex<GaplessQueue>>,
        about_to_finish: Arc<AboutToFinishCalls>,
    }

    impl Trace {
        fn new(runtime: &GstPlaybackRuntime) -> Self {
            Self {
                pipeline: PipelineTrace::new(&runtime.playbin),
                queue: Arc::clone(&runtime.queue_state),
                about_to_finish: Arc::clone(&runtime.about_to_finish),
            }
        }

        /// Report `what` the test waited for, `engine`, a description of
        /// the engine, the queue, and what the pipeline does.
        fn report(&self, what: &str, engine: &str) -> String {
            let queue = match self.queue.try_lock() {
                Ok(queue) => format!(
                    "free, current row {:?}, successor handed to the pipeline: {}",
                    queue.current_index(),
                    queue.successor_handed_to_pipeline()
                ),
                Err(std::sync::TryLockError::WouldBlock) => "held".to_string(),
                Err(std::sync::TryLockError::Poisoned(_)) => "poisoned".to_string(),
            };
            let details = format!(
                "  about-to-finish: emitted {} times, the handler returned {} times\n\
                 {engine}  queue lock: {queue}\n",
                self.about_to_finish.emitted.load(Ordering::SeqCst),
                self.about_to_finish.returned.load(Ordering::SeqCst),
            );
            self.pipeline.report(what, &details)
        }
    }

    #[derive(Debug, Clone)]
    struct Change {
        path: PathBuf,
        index: usize,
        kind: TrackChangeKind,
        token: u64,
    }

    /// Drives the engine as the bridge does and records what it reports.
    struct Engine {
        commands: Sender<PlaybackCommand>,
        events: Receiver<PlaybackEvent>,
        analysis: Receiver<AnalysisCommand>,
        /// The engine's pipeline, to post messages on its bus.
        playbin: gst::Element,
        /// The engine's queue, to seed its shuffle.
        queue: Arc<Mutex<GaplessQueue>>,
        /// The engine's order of type finding and state changes.
        activation: Arc<SourceActivation>,
        snapshot: PlaybackSnapshot,
        snapshots: Vec<PlaybackSnapshot>,
        changes: Vec<Change>,
        errors: Vec<PlaybackError>,
        /// Positions of the `Seeked` events.
        seeked: Vec<Duration>,
        /// Levels of the `OutsideVolume` events.
        outside_volumes: Vec<f32>,
        prepared: Vec<PathBuf>,
        cancelled_staging: usize,
        trace: Trace,
        /// What the test checks with the engine, which a report names, when
        /// it checks several things with engines of their own.
        case: Option<String>,
        /// When the engine last reported an event.
        last_event_at: Option<Instant>,
        /// The engine's thread, which returns what it left behind.
        thread: std::thread::JoinHandle<EngineExit>,
    }

    impl Engine {
        fn start() -> Self {
            Self::start_with_clock(clock::system_clock())
        }

        /// Start an engine that stamps its position samples with `clock`.
        fn start_with_clock(clock: MonotonicClock) -> Self {
            Self::start_configured(|runtime| runtime.clock = clock)
        }

        /// Start an engine whose runtime `configure` sets up.
        fn start_configured(configure: impl FnOnce(&mut GstPlaybackRuntime)) -> Self {
            Self::start_on(fake_output, configure)
        }

        /// Start an engine that plays to the output `build_output` makes.
        fn start_with_output(build_output: fn() -> anyhow::Result<gst::Element>) -> Self {
            Self::start_on(build_output, |_| {})
        }

        /// Start an engine that plays to the output `build_output` makes,
        /// and whose runtime `configure` sets up.
        fn start_on(
            build_output: fn() -> anyhow::Result<gst::Element>,
            configure: impl FnOnce(&mut GstPlaybackRuntime),
        ) -> Self {
            gst::init().unwrap();
            let (analysis_tx, analysis) = unbounded();
            let (event_tx, events) = unbounded();
            let (mut runtime, bus) =
                start_gst_engine(event_tx, analysis_tx, || Ok((build_output()?, None)))
                    .expect("engine starts");
            configure(&mut runtime);
            let playbin = runtime.playbin.clone();
            let queue = Arc::clone(&runtime.queue_state);
            let activation = Arc::clone(&runtime.source_activation);
            let trace = Trace::new(&runtime);
            let (commands, command_rx) = unbounded();
            let thread = std::thread::spawn(move || run_gst_engine(runtime, &bus, &command_rx));
            Self {
                commands,
                events,
                analysis,
                playbin,
                queue,
                activation,
                snapshot: PlaybackSnapshot::default(),
                snapshots: Vec::new(),
                changes: Vec::new(),
                errors: Vec::new(),
                seeked: Vec::new(),
                outside_volumes: Vec::new(),
                prepared: Vec::new(),
                cancelled_staging: 0,
                trace,
                case: None,
                last_event_at: None,
                thread,
            }
        }

        fn send(&self, command: PlaybackCommand) {
            self.commands.send(command).unwrap();
        }

        /// Describe what the engine and its pipeline do, for a wait for
        /// `what` that timed out.
        fn report(&self, what: &str) -> String {
            let snapshot = &self.snapshot;
            let engine = format!(
                "  last snapshot: {:?}, row {:?}, position {:?} of {:?}, current {:?}\n  \
                 last event {:?} ago\n  changes: {:?}\n  errors: {:?}\n  \
                 staged spectrograms: {:?}, cancelled {}\n",
                snapshot.state,
                snapshot.current_queue_index,
                snapshot.position,
                snapshot.duration,
                snapshot.current,
                self.last_event_at.map(|at| at.elapsed()),
                self.changes,
                self.errors,
                self.prepared,
                self.cancelled_staging,
            );
            let files = describe_error_files(&self.errors);
            let what = match &self.case {
                Some(case) => format!("{case}: {what}"),
                None => what.to_owned(),
            };
            self.trace.report(&what, &format!("{engine}{files}"))
        }

        /// Poll and record until `done` holds, or panic with a report of
        /// `what` was awaited.
        #[track_caller]
        fn wait_until(&mut self, what: &str, mut done: impl FnMut(&Self) -> bool) {
            let deadline = Instant::now() + TIMEOUT;
            loop {
                if done(self) {
                    return;
                }
                assert!(Instant::now() < deadline, "{}", self.report(what));
                self.send(PlaybackCommand::Poll);
                while let Ok(event) = self.events.recv_timeout(Duration::from_millis(20)) {
                    self.last_event_at = Some(Instant::now());
                    self.record(event);
                }
                while let Ok(command) = self.analysis.try_recv() {
                    match command {
                        AnalysisCommand::PrepareGaplessContinuation { path } => {
                            self.prepared.push(path);
                        }
                        AnalysisCommand::CancelStagedContinuation => self.cancelled_staging += 1,
                        _ => {}
                    }
                }
            }
        }

        fn record(&mut self, event: PlaybackEvent) {
            match event {
                PlaybackEvent::Snapshot(snapshot) => {
                    assert!(
                        snapshot.state == PlaybackState::Playing || !snapshot.position_advancing,
                        "only playback that plays advances: {snapshot:?}"
                    );
                    self.snapshots.push(snapshot.clone());
                    self.snapshot = snapshot;
                }
                PlaybackEvent::TrackChanged {
                    path,
                    queue_index,
                    kind,
                    track_token,
                    snapshot,
                } => {
                    self.changes.push(Change {
                        path,
                        index: queue_index,
                        kind,
                        token: track_token,
                    });
                    self.record(PlaybackEvent::Snapshot(snapshot));
                }
                PlaybackEvent::Error(error) => self.errors.push(error),
                PlaybackEvent::Seeked { position } => self.seeked.push(position),
                PlaybackEvent::PathsRemapped => {}
                PlaybackEvent::AudioDevices(_) => {}
                PlaybackEvent::OutsideVolume { level, .. } => self.outside_volumes.push(level),
            }
        }

        /// Every queue edit reports a snapshot, even an empty append. Use
        /// it to observe the result of a command that may emit nothing.
        #[track_caller]
        fn wait_for_fresh_snapshot(&mut self) {
            let previous = self.snapshot.queue_commands;
            self.send(PlaybackCommand::AddToQueue(Vec::new()));
            self.listen_until("the engine did not answer the append", |engine| {
                engine.snapshot.queue_commands > previous
            });
        }

        /// Wait until about-to-finish staged `successor`.
        #[track_caller]
        fn wait_for_window(&mut self, successor: &Path) {
            let what = format!("about-to-finish did not stage {}", successor.display());
            self.wait_until(&what, |engine| {
                engine.prepared.iter().any(|path| path == successor)
            });
        }

        /// Wait inside the window until the current track has played 1 s,
        /// so a command that the test sends next meets a settled pipeline
        /// rather than uridecodebin3's switch of its input to the successor.
        /// The engine orders its state changes against that switch (see
        /// `InputSwitches`), and the tests that force the switch during a
        /// state change cover that ordering (see `SwitchHold`).
        #[track_caller]
        fn wait_for_settled_window(&mut self, successor: &Path) {
            self.wait_for_window(successor);
            let row = self.snapshot.current_queue_index;
            self.wait_until("the current track did not play 1 s", |engine| {
                engine.snapshot.position >= Duration::from_secs(1)
            });
            assert_eq!(
                self.snapshot.current_queue_index, row,
                "the successor is not audible yet"
            );
        }

        #[track_caller]
        fn wait_for_errors(&mut self, count: usize) -> PlaybackError {
            self.wait_until(&format!("expected {count} errors"), |engine| {
                engine.errors.len() >= count
            });
            self.errors[count - 1].clone()
        }

        /// Post `message` on the pipeline's bus.
        fn post(&self, message: gst::Message) {
            self.playbin.bus().unwrap().post(message).unwrap();
        }

        /// Post an error from an element that every input shares, such as
        /// a decoder, so the error names no file.
        fn post_shared_error(&self, error: impl gst::MessageErrorDomain, text: &str) {
            self.post(
                gst::message::Error::builder(error, text)
                    .src(&self.playbin)
                    .build(),
            );
        }

        #[track_caller]
        fn wait_for_changes(&mut self, count: usize) -> Change {
            self.wait_until(&format!("expected {count} track changes"), |engine| {
                engine.changes.len() >= count
            });
            self.changes[count - 1].clone()
        }

        /// Wait until the snapshot shows row `index` with about `duration`,
        /// which identifies the fixture the pipeline plays.
        #[track_caller]
        fn wait_for_playing(&mut self, index: usize, duration: Duration) {
            self.wait_until(
                &format!("expected row {index} lasting {duration:?}"),
                |engine| {
                    engine.snapshot.current_queue_index == Some(index)
                        && engine.snapshot.duration.abs_diff(duration) < Duration::from_millis(100)
                },
            );
        }
    }

    /// Whether the files that `errors` name exist, and what their
    /// directories hold, for a report: a test's own fixture that is missing
    /// points to the test rather than the engine.
    fn describe_error_files(errors: &[PlaybackError]) -> String {
        use std::fmt::Write as _;
        let mut files = String::new();
        for path in errors.iter().filter_map(|error| error.path.as_deref()) {
            let entries = path
                .parent()
                .and_then(|dir| std::fs::read_dir(dir).ok())
                .map(|entries| {
                    entries
                        .filter_map(Result::ok)
                        .map(|entry| entry.file_name())
                        .collect::<Vec<_>>()
                });
            let _ = writeln!(
                files,
                "  {} exists: {}, its directory holds {entries:?}",
                path.display(),
                path.exists(),
            );
        }
        files
    }

    #[derive(Debug, Clone, Copy)]
    enum Expect {
        Manual,
        Gapless,
        /// After a failure, which can leave only end of stream to start the
        /// next track.
        Automatic,
    }

    fn assert_change(change: &Change, path: &Path, index: usize, expect: Expect) {
        assert_eq!(
            (change.path.as_path(), change.index),
            (path, index),
            "{change:?}"
        );
        let matches = match expect {
            Expect::Manual => matches!(change.kind, TrackChangeKind::Manual),
            Expect::Gapless => matches!(change.kind, TrackChangeKind::Gapless),
            Expect::Automatic => matches!(
                change.kind,
                TrackChangeKind::Gapless | TrackChangeKind::Natural
            ),
        };
        assert!(matches, "expected {expect:?}, got {change:?}");
    }

    fn millis(value: u64) -> Duration {
        Duration::from_millis(value)
    }

    /// The states and repeat modes a track is started from in the tests of
    /// one-step starts.
    const START_CASES: [(PlaybackState, RepeatMode); 5] = [
        (PlaybackState::Stopped, RepeatMode::Off),
        (PlaybackState::Paused, RepeatMode::Off),
        (PlaybackState::Playing, RepeatMode::Off),
        (PlaybackState::Stopped, RepeatMode::One),
        (PlaybackState::Playing, RepeatMode::One),
    ];

    /// Start an engine on `queue`'s first row in the state `from`, send it
    /// `start`, and check that it changes track once, to `row` of `played`,
    /// which every snapshot of the track reports playing under that change's
    /// token, and that the track goes on to its successor as one started
    /// with Play does.
    fn assert_started_once(
        (from, repeat): (PlaybackState, RepeatMode),
        queue: Vec<PathBuf>,
        start: PlaybackCommand,
        played: &[PathBuf],
        row: usize,
    ) {
        let case = format!("{start:?} from {from:?}, repeat {repeat:?}");
        let mut engine = Engine::start();
        engine.case = Some(case.clone());
        engine.send(PlaybackCommand::SetRepeatMode(repeat));
        engine.send(PlaybackCommand::LoadQueue(queue));
        engine.wait_for_changes(1);
        if from != PlaybackState::Stopped {
            engine.send(PlaybackCommand::Play);
            engine.wait_until(&format!("{case}: the old track did not play"), |engine| {
                engine.snapshot.state == PlaybackState::Playing
                    && engine.snapshot.position >= millis(200)
            });
        }
        if from == PlaybackState::Paused {
            engine.send(PlaybackCommand::Pause);
            engine.wait_until(&format!("{case}: the old track did not pause"), |engine| {
                engine.snapshot.state == PlaybackState::Paused
            });
        }
        let snapshots = engine.snapshots.len();
        let target = &played[row];

        engine.send(start);
        let change = engine.wait_for_changes(2);
        assert_change(&change, target, row, Expect::Manual);
        engine.wait_until(&format!("{case}: the row did not play"), |engine| {
            engine.snapshot.current.as_ref() == Some(target)
                && engine.snapshot.position >= millis(300)
        });
        assert_eq!(engine.changes.len(), 2, "{case}: {:?}", engine.changes);
        // The UI never sees the track stopped or paused first.
        for snapshot in &engine.snapshots[snapshots..] {
            if snapshot.current.as_ref() != Some(target) {
                continue;
            }
            assert_eq!(
                (
                    snapshot.state,
                    snapshot.current_queue_index,
                    snapshot.track_token
                ),
                (PlaybackState::Playing, Some(row), change.token),
                "{case}"
            );
        }

        let successor = if repeat == RepeatMode::One {
            row
        } else {
            row + 1
        };
        assert_change(
            &engine.wait_for_changes(3),
            &played[successor],
            successor,
            Expect::Gapless,
        );
        assert!(engine.errors.is_empty(), "{case}: {:?}", engine.errors);
    }

    #[test]
    fn a_queue_played_from_any_state_changes_track_once_and_is_reported_playing() {
        let fixtures = Fixtures::new("play-queue");
        let old = fixtures.wav("old.wav", 4_000);
        let played = vec![fixtures.wav("a.wav", 1_500), fixtures.wav("b.wav", 4_000)];
        for case in START_CASES {
            assert_started_once(
                case,
                vec![old.clone()],
                PlaybackCommand::PlayQueue(played.clone()),
                &played,
                0,
            );
        }
    }

    #[test]
    fn a_row_started_from_any_state_changes_track_once_and_is_reported_playing() {
        let fixtures = Fixtures::new("start-at");
        let queue = vec![
            fixtures.wav("a.wav", 4_000),
            fixtures.wav("b.wav", 1_500),
            fixtures.wav("c.wav", 4_000),
        ];
        for case in START_CASES {
            assert_started_once(case, queue.clone(), PlaybackCommand::StartAt(1), &queue, 1);
        }
    }

    #[test]
    fn a_loaded_queue_keeps_the_playback_state() {
        let fixtures = Fixtures::new("load-queue-state");
        let old = fixtures.wav("old.wav", 4_000);
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![old]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the old track did not play", |engine| {
            engine.snapshot.state == PlaybackState::Playing
        });
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("the old track did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });

        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        assert_change(&engine.wait_for_changes(2), &a, 0, Expect::Manual);
        assert_eq!(engine.playbin.current_state(), gst::State::Ready);
        assert_eq!(engine.playbin.pending_state(), gst::State::VoidPending);
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
    }

    /// A session restored at a later row opens that row alone, stopped,
    /// and Play starts it and goes on to its successor gapless, also with
    /// shuffle and Repeat-One on as the session saved them (#760).
    #[test]
    fn a_queue_loaded_at_a_row_opens_it_stopped_in_one_change_and_plays_on_from_it() {
        let fixtures = Fixtures::new("load-queue-at");
        let queue = vec![
            fixtures.wav("a.wav", 4_000),
            fixtures.wav("b.wav", 1_500),
            fixtures.wav("c.wav", 4_000),
        ];
        let cases = [
            (RepeatMode::Off, false),
            (RepeatMode::One, false),
            (RepeatMode::Off, true),
        ];
        for (repeat, shuffle) in cases {
            let case = format!("repeat {repeat:?}, shuffle {shuffle}");
            let mut engine = Engine::start();
            engine.case = Some(case.clone());
            // As a restored session does.
            engine.send(PlaybackCommand::SetRepeatMode(repeat));
            engine.send(PlaybackCommand::SetShuffle(shuffle));
            engine.send(PlaybackCommand::LoadQueueAt {
                paths: queue.clone(),
                current: 1,
            });
            let change = engine.wait_for_changes(1);
            assert_change(&change, &queue[1], 1, Expect::Manual);
            assert_eq!(engine.playbin.current_state(), gst::State::Ready);
            assert_eq!(engine.playbin.pending_state(), gst::State::VoidPending);
            assert_eq!(engine.changes.len(), 1, "{case}: {:?}", engine.changes);
            assert_eq!(
                (
                    engine.snapshot.current.as_ref(),
                    engine.snapshot.current_queue_index,
                    engine.snapshot.state,
                    engine.snapshot.position,
                    engine.snapshot.track_token,
                ),
                (
                    Some(&queue[1]),
                    Some(1),
                    PlaybackState::Stopped,
                    Duration::ZERO,
                    change.token,
                ),
                "{case}"
            );

            engine.send(PlaybackCommand::Play);
            engine.wait_until(&format!("{case}: the row did not play"), |engine| {
                engine.snapshot.state == PlaybackState::Playing
                    && engine.snapshot.current_queue_index == Some(1)
                    && engine.snapshot.position >= millis(300)
            });
            assert_eq!(engine.changes.len(), 1, "{case}: {:?}", engine.changes);
            let successor = engine.wait_for_changes(2);
            let row = match (repeat, shuffle) {
                (RepeatMode::One, _) => 1,
                (_, false) => 2,
                // Shuffle picks either other row.
                (_, true) => successor.index,
            };
            assert_ne!((shuffle, row), (true, 1), "{case}: {successor:?}");
            assert_change(&successor, &queue[row], row, Expect::Gapless);
            assert!(engine.errors.is_empty(), "{case}: {:?}", engine.errors);
        }
    }

    impl Engine {
        // Unlike regular playback the scrub output keeps reporting while
        // paused. Check each event instead of waiting for a quiet bus.
        fn wait_scrub(&mut self, what: &str, done: impl Fn(&Self) -> bool) {
            let deadline = Instant::now() + TIMEOUT;
            while !done(self) {
                let event = self
                    .events
                    .recv_deadline(deadline)
                    .unwrap_or_else(|_| panic!("{}", self.report(what)));
                self.record(event);
                assert!(self.errors.is_empty(), "{:?}", self.errors);
            }
        }
    }

    #[test]
    fn play_reuses_the_scrub_cue_then_returns_to_the_marker() {
        let fixtures = Fixtures::new("playback-marker");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            fixtures.wav("mark.wav", 6000)
        ]));
        let track_token = engine.wait_for_changes(1).token;
        let marker = |position| PlaybackCommand::SetPlaybackMarker {
            track_token,
            position,
        };
        engine.send(marker(Some(millis(1500))));
        engine.send(PlaybackCommand::TogglePlayPause);
        engine.wait_until("start from stopped marker", |e| {
            e.snapshot.position_advancing && !e.seeked.is_empty()
        });
        assert!(engine.seeked[0].abs_diff(millis(1500)) < millis(10));
        let first = engine.snapshot.marker_play_serial;
        assert_ne!(first, 0);
        assert!(engine
            .snapshots
            .iter()
            .any(|s| s.marker_play_serial == first
                && s.position == millis(1500)
                && !s.position_advancing));
        engine.send(PlaybackCommand::Scrub(ScrubCommand::Begin {
            id: 8,
            track_token,
            origin: millis(800),
            rate: 0.0,
        }));
        engine.send(PlaybackCommand::Scrub(ScrubCommand::End { id: 8 }));
        engine.send(PlaybackCommand::TogglePlayPause);
        engine.wait_until("resume after release", |e| {
            e.seeked.len() >= 2
                && e.snapshot.position > millis(950)
                && e.snapshot.position_advancing
        });
        assert_eq!(engine.seeked.len(), 2);
        assert_eq!(engine.snapshot.playback_marker, Some(millis(800)));
        let resumed = engine.snapshot.marker_play_serial;
        assert!(resumed > first);
        engine.send(PlaybackCommand::TogglePlayPause);
        engine.wait_until("pause past marker", |e| {
            e.snapshot.state == PlaybackState::Paused
        });
        assert!(engine.snapshot.position > millis(900));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("replay", |e| {
            e.seeked.len() >= 3 && e.snapshot.position_advancing
        });
        assert!(engine.seeked[2].abs_diff(millis(800)) < millis(10));
        assert!(engine.snapshot.marker_play_serial > resumed);
        assert_eq!(engine.snapshot.seek_serial, 0);
        engine.send(marker(None));
        engine.wait_until("clear marker", |e| e.snapshot.playback_marker.is_none());
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn scrub_and_marker_play_supersede_pending_seeks_without_losing_their_serials() {
        let fixtures = Fixtures::new("scrub-seek");
        for flac in [false, true] {
            let path = fixtures.wav_or_flac(flac, "seek", 6000);
            let mut engine = DirectEngine::start();
            engine.play_until_opened(vec![path], RepeatMode::Off);
            engine.wait_until("playing", |r| r.snapshot.position_advancing);
            let r = &mut engine.runtime;
            r.pause();
            r.seek(millis(3000), 1);
            // No bus messages or locator replies until the scrub parks.
            assert!(r.seek_pending());
            r.scrub_command(ScrubCommand::Begin {
                id: 1,
                track_token: r.snapshot.track_token,
                origin: millis(1500),
                rate: 0.0,
            });
            r.scrub_command(ScrubCommand::End { id: 1 });
            engine.wait_until("parked", |r| !r.seek_pending());
            assert_eq!(engine.runtime.snapshot.seek_serial, 1);
            assert_eq!(engine.runtime.snapshot.seek_landed_serial, 0);
            assert!(engine.runtime.snapshot.position.abs_diff(millis(1500)) < millis(50));

            let r = &mut engine.runtime;
            r.seek(millis(4000), 1);
            assert!(r.seek_pending());
            r.snapshot
                .set_playback_marker(r.snapshot.track_token, Some(millis(2000)));
            r.play_from_marker();
            engine.wait_until("playing from marker", |r| {
                !r.seek_pending() && r.snapshot.position_advancing
            });
            assert_eq!(engine.runtime.snapshot.seek_serial, 2);
            assert_eq!(engine.runtime.snapshot.seek_landed_serial, 0);
        }
    }

    #[test]
    fn play_after_a_scrub_reports_a_track_that_never_prerolls() {
        let fixtures = Fixtures::new("scrub-stalled");
        let a = fixtures.wav("a.wav", 4000);
        let b = fixtures.wav("b.wav", 4000);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a, b.clone()], RepeatMode::Off);
        engine.runtime.pause();
        let hold = hold_reads(&b);
        engine.runtime.apply_command(PlaybackCommand::PlayAt(1));
        engine.wait_until("read of the paused track", |_| hold.holds_a_read());
        let r = &mut engine.runtime;
        r.scrub_command(ScrubCommand::Begin {
            id: 1,
            track_token: r.snapshot.track_token,
            origin: millis(1500),
            rate: 0.0,
        });
        r.scrub_command(ScrubCommand::End { id: 1 });
        r.play();
        // The park cue is waiting for preroll. Only time it while the
        // listener is still asking to play.
        r.pause();
        r.playing_state_timeout = Duration::ZERO;
        let paused_deadline = r.stuck_state_change_due();
        r.play();
        let reported = r.check_stuck_state_change();
        hold.release();
        assert!(paused_deadline.is_none());
        assert!(reported);
        assert_eq!(r.snapshot.state, PlaybackState::Stopped);
    }

    #[test]
    fn play_during_a_flac_scrub_waits_for_the_park_frame() {
        let fixtures = Fixtures::new("scrub-play");
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![fixtures.flac("play.flac", 6000)], RepeatMode::Off);
        engine.wait_until("playing", |r| r.snapshot.position_advancing);
        let r = &mut engine.runtime;
        r.scrub_command(ScrubCommand::Begin {
            id: 1,
            track_token: r.snapshot.track_token,
            origin: millis(2500),
            rate: 0.0,
        });
        engine.wait_until("paused", |r| {
            r.playbin.current_state() == gst::State::Paused
        });
        engine.runtime.apply_command(PlaybackCommand::Play);
        // The locator's reply has not been processed yet.
        let r = &engine.runtime;
        assert!(r.locating.is_some());
        assert_ne!(r.playbin.current_state(), gst::State::Playing);
        assert_ne!(r.playbin.pending_state(), gst::State::Playing);
        engine.wait_until("playing from the scrub", |r| r.snapshot.position_advancing);
        assert!(engine.runtime.snapshot.position >= millis(2500));
    }

    #[test]
    fn scrub_from_stop_reverses_parks_and_resumes_on_the_same_play() {
        let fixtures = Fixtures::new("scrub");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            fixtures.wav("a.wav", 4000),
            fixtures.wav("b.wav", 4000),
        ]));
        let token = engine.wait_for_changes(1).token;
        engine.send(PlaybackCommand::Scrub(ScrubCommand::Begin {
            id: 1,
            track_token: token,
            origin: millis(1500),
            rate: 1.0,
        }));
        engine.wait_scrub("no scrub output", |e| {
            e.snapshot.scrub_travel >= millis(100)
        });
        assert!(engine.snapshot.position >= millis(1600));
        assert!(engine.snapshot.scrub_rate > 0.99);
        let forward_at = engine.snapshot.position_sampled_at;
        engine.send(PlaybackCommand::Scrub(ScrubCommand::Rate {
            id: 1,
            rate: -1.0,
        }));
        engine.send(PlaybackCommand::Scrub(ScrubCommand::End { id: 2 }));
        engine.wait_scrub("did not reverse", |e| e.snapshot.position < millis(1450));
        assert!(engine.snapshot.scrub_rate < -0.99);
        assert!(engine.snapshot.position_sampled_at > forward_at);
        engine.send(PlaybackCommand::Scrub(ScrubCommand::End { id: 1 }));
        engine.wait_scrub("did not park", |e| {
            e.snapshot.scrub_id == 0 && e.seeked.last().is_some_and(|p| *p < millis(1450))
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        assert_eq!(engine.snapshot.seek_serial, 0);
        let parked = engine.snapshot.position;
        assert_eq!(engine.snapshot.playback_marker, Some(parked));
        let cues = engine.seeked.len();
        engine.send(PlaybackCommand::Play);
        engine.wait_until("did not resume", |e| {
            e.snapshot.position > parked + millis(100)
        });
        assert_eq!(engine.seeked.len(), cues);
        assert_eq!(engine.snapshot.track_token, token);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn scrub_in_gapless_window_parks_before_successor_and_rejects_stale_gestures() {
        for repeat in [RepeatMode::Off, RepeatMode::One] {
            let fixtures = Fixtures::new("scrub-window");
            let a = fixtures.flac("a.flac", 2500);
            let b = fixtures.flac("b.flac", 3000);
            let mut engine = Engine::start();
            engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
            engine.send(PlaybackCommand::SetRepeatMode(repeat));
            engine.send(PlaybackCommand::Play);
            let successor = if repeat == RepeatMode::One { &a } else { &b };
            engine.wait_for_settled_window(successor);
            let token = engine.snapshot.track_token;
            let begin = PlaybackCommand::Scrub(ScrubCommand::Begin {
                id: 9,
                track_token: token,
                origin: millis(1900),
                rate: -0.5,
            });
            engine.send(begin.clone());
            engine.wait_scrub("no reverse audio", |e| {
                e.snapshot.scrub_travel >= millis(40)
            });
            engine.send(PlaybackCommand::Scrub(ScrubCommand::End { id: 9 }));
            engine.wait_scrub("did not park before the boundary", |e| {
                e.snapshot.scrub_id == 0 && !e.seeked.is_empty()
            });
            assert_eq!(engine.snapshot.state, PlaybackState::Paused);
            assert_eq!(engine.snapshot.track_token, token);
            assert!(engine.snapshot.position < millis(1900));
            engine.send(PlaybackCommand::Play);
            let change = engine.wait_for_changes(2);
            assert_change(
                &change,
                successor,
                usize::from(repeat != RepeatMode::One),
                Expect::Gapless,
            );
            engine.send(begin);
            engine.wait_until("successor did not advance", |e| {
                e.snapshot.position >= millis(100)
            });
            assert_eq!(engine.snapshot.scrub_id, 0);
            assert_eq!(engine.snapshot.playback_marker, None);
            assert_eq!(engine.snapshot.scrub_travel, Duration::ZERO);
            assert!(engine.errors.is_empty(), "{:?}", engine.errors);
        }
    }

    fn edit_title(path: &Path) {
        use crate::tag_editor::{load_rows_for_paths, save_rows};
        let mut request = serde_json::to_value(load_rows_for_paths(&[path.to_owned()])).unwrap();
        request["rows"][0]["title"] = "Edited title".into();
        request["rows"][0]["changedFields"] = serde_json::json!(["title"]);
        let saved =
            serde_json::to_value(save_rows(serde_json::from_value(request).unwrap())).unwrap();
        assert_eq!(saved["results"][0]["ok"], true, "{saved}");
    }

    #[test]
    fn paused_tag_edit_resumes_only_the_edited_recording() {
        let fixtures = Fixtures::new("edit-resume");
        let path = fixtures.flac("track.flac", 5000);
        let mut engine = DirectEngine::start();
        engine.cue_and_wait(vec![path.clone()], millis(1000));
        // The bridge can save this snapshot on quit without another poll.
        let paused = engine.runtime.snapshot.clone();
        edit_title(&path);
        let saved = paused.recording_stamp().unwrap();
        drop(engine);

        let mut restored = DirectEngine::start();
        restored
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![path.clone()]));
        restored.runtime.cue(paused.position, saved);
        assert_eq!(restored.runtime.snapshot.state, PlaybackState::Paused);
        restored.wait_until("resume seek", |r| !r.seek_pending() && r.restart.is_none());
        assert!(restored.runtime.snapshot.position.abs_diff(millis(1000)) < millis(50));

        // Even a later Ferrous save of an unrelated replacement must not
        // carry the old recording's position over to it.
        std::fs::rename(fixtures.flac("other.flac", 6000), &path).unwrap();
        edit_title(&path);
        // A pipeline restart (such as an output change) keeps this play.
        restored.runtime.restart_at_current_position();
        assert_eq!(restored.runtime.snapshot.recording_stamp(), Some(saved));
        let mut other = DirectEngine::start();
        other
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![path]));
        other.runtime.cue(paused.position, saved);
        assert_eq!(other.runtime.snapshot.state, PlaybackState::Stopped);
        assert_eq!(other.runtime.snapshot.position, Duration::ZERO);
    }

    #[test]
    fn paused_tag_edit_allows_scrubbing_the_edited_recording() {
        let fixtures = Fixtures::new("edit-scrub");
        let path = fixtures.flac("track.flac", 5000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![path.clone()]));
        engine.send(PlaybackCommand::Cue {
            position: millis(1000),
            expected: FileStamp::of(&path).unwrap(),
        });
        engine.wait_until("cue", |e| !e.seeked.is_empty());
        edit_title(&path);
        let track_token = engine.snapshot.track_token;
        let begin = |id| {
            PlaybackCommand::Scrub(ScrubCommand::Begin {
                id,
                track_token,
                origin: millis(1000),
                rate: 1.0,
            })
        };
        engine.send(begin(1));
        engine.wait_scrub("scrub after editing", |e| {
            e.snapshot.scrub_travel > millis(50)
        });
        engine.send(PlaybackCommand::Scrub(ScrubCommand::End { id: 1 }));
        engine.wait_scrub("park", |e| e.snapshot.scrub_id == 0 && e.seeked.len() == 2);

        // A different inode with the edited file's size and mtime is
        // still not the recording being scrubbed.
        let other = fixtures.dir.join("other.flac");
        std::fs::copy(&path, &other).unwrap();
        let modified = std::fs::metadata(&path).unwrap().modified().unwrap();
        std::fs::File::open(&other)
            .unwrap()
            .set_modified(modified)
            .unwrap();
        std::fs::rename(other, &path).unwrap();
        engine.send(begin(2));
        assert_eq!(
            engine.wait_for_errors(1).outcome,
            PlaybackErrorOutcome::ScrubFailed
        );
    }

    #[test]
    fn a_cue_opens_the_stopped_track_paused_at_its_position_and_play_goes_on_from_there() {
        let fixtures = Fixtures::new("cue");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        // As a restored session does.
        engine.send(PlaybackCommand::LoadQueueAt {
            paths: vec![a, b.clone()],
            current: 1,
        });
        engine.send(PlaybackCommand::Cue {
            position: millis(2_500),
            expected: FileStamp::of(&b).expect("stamp"),
        });
        engine.wait_until("the cue did not land", |engine| !engine.seeked.is_empty());
        assert!(
            engine.seeked[0].abs_diff(millis(2_500)) < millis(50),
            "{:?}",
            engine.seeked
        );
        engine.wait_until("the cue did not report its landing", |engine| {
            engine.snapshot.position.abs_diff(millis(2_500)) < millis(50)
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        assert_eq!(engine.snapshot.current.as_deref(), Some(b.as_path()));
        assert_eq!(engine.snapshot.current_queue_index, Some(1));
        // A cue takes no seek serial, which the UI counts for its own seeks.
        assert_eq!(engine.snapshot.seek_serial, 0);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);

        // It stays paused there.
        let paused_at = engine.snapshot.position;
        engine.wait_for_fresh_snapshot();
        assert_eq!(engine.playbin.current_state(), gst::State::Paused);
        assert_eq!(engine.playbin.pending_state(), gst::State::VoidPending);
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        assert_eq!(engine.snapshot.position, paused_at);

        // Play goes on from the position, not from the start.
        let played_from = engine.snapshots.len();
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not advance", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(2_800)
        });
        assert!(
            engine.snapshots[played_from..]
                .iter()
                .all(|snapshot| snapshot.position >= millis(2_400)),
            "played from the start"
        );
        // The restored track is the only one opened.
        assert_eq!(engine.changes.len(), 1, "{:?}", engine.changes);
        assert_change(&engine.changes[0], &b, 1, Expect::Manual);
    }

    #[test]
    fn a_cue_for_a_missing_file_says_why_the_track_did_not_resume() {
        let fixtures = Fixtures::new("cue-missing");
        // Removed, or on a drive that is not connected, since it was saved.
        let gone = fixtures.dir.join("gone.wav");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![gone.clone()]));
        engine.send(PlaybackCommand::Cue {
            position: millis(2_500),
            expected: FileStamp {
                size: 1,
                modified_ns: 2,
            },
        });
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(gone.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::NotResumed);
        assert!(
            error.message().contains("the file is gone"),
            "{}",
            error.message()
        );
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
        assert!(engine.seeked.is_empty());
    }

    #[test]
    fn a_cue_past_any_clock_time_does_not_stop_the_engine() {
        let fixtures = Fixtures::new("cue-overflow");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Cue {
            position: Duration::from_millis(u64::MAX),
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.wait_until("the cue was not taken", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        // The engine still takes commands.
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("the engine did not stop the track", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert!(!engine.thread.is_finished(), "the engine thread ended");
    }

    #[test]
    fn a_cue_for_a_changed_file_leaves_the_track_stopped_at_its_start() {
        let fixtures = Fixtures::new("cue-changed");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = Engine::start();
        let saved = FileStamp::of(&a).expect("stamp");
        // The file was replaced since its position was saved.
        let changed = FileStamp {
            size: saved.size + 1,
            ..saved
        };
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Cue {
            position: millis(2_500),
            expected: changed,
        });
        engine.wait_until("the track was not loaded", |engine| {
            engine.snapshot.current.as_deref() == Some(a.as_path())
        });
        engine.wait_for_fresh_snapshot();
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
        assert!(engine.seeked.is_empty());

        // Nor does a cue move a track that plays.
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not start", |engine| {
            engine.snapshot.state == PlaybackState::Playing
        });
        engine.send(PlaybackCommand::Cue {
            position: millis(3_000),
            expected: saved,
        });
        engine.wait_for_fresh_snapshot();
        engine.wait_until("playback did not advance", |engine| {
            engine.snapshot.position_advancing && engine.snapshot.position >= millis(300)
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        assert!(engine.snapshot.position < millis(2_000));
        assert!(engine.seeked.is_empty());
    }

    #[test]
    fn stop_after_current_withdraws_a_staged_mark_and_finishes_the_track() {
        let fixtures = Fixtures::new("stop-after-staged");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        // Only the marked successor has samples above half scale.
        let c = fixtures.dir.join("c.wav");
        std::fs::write(&c, wav_bytes(WAV_RATE, 1, &vec![24_000; 40_000])).unwrap();
        let mut engine = Engine::start();
        let rendered = record_rendered(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b, c.clone()]));
        engine.send(PlaybackCommand::SetShuffle(true));
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&c);
        let track_token = engine.snapshot.track_token;
        engine.send(PlaybackCommand::SetStopAfterCurrent {
            track_token,
            enabled: true,
        });
        engine.wait_until("the staged successor was not withdrawn", |e| {
            e.cancelled_staging == 1 && e.snapshot.stop_after_current
        });
        engine.wait_until("the current track did not finish", |e| {
            e.snapshot.state == PlaybackState::Stopped
        });
        {
            let buffers = rendered.lock().unwrap();
            assert!(buffers.last().unwrap().stream_time > millis(3_700));
            assert!(buffers.iter().all(|buffer| buffer.loud_at.is_none()));
        }
        assert_eq!(engine.changes.len(), 1);
        assert_eq!(engine.snapshot.current.as_ref(), Some(&a));
        assert_eq!(engine.snapshot.position, Duration::ZERO);
        assert!(!engine.snapshot.stop_after_current);
        assert_eq!(engine.snapshot.repeat_mode, RepeatMode::One);
        assert!(engine.snapshot.shuffle_enabled);
        assert_eq!(*engine.snapshot.play_next, [2]);
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the stopped track did not replay", |e| {
            e.snapshot.state == PlaybackState::Playing && e.snapshot.position_advancing
        });
        assert_eq!(engine.snapshot.current.as_ref(), Some(&a));
        engine.send(PlaybackCommand::Next);
        assert_change(&engine.wait_for_changes(2), &c, 2, Expect::Manual);
    }

    #[test]
    fn video_audio_plays_without_video_decoders() {
        let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures");
        for ext in ["webm", "mp4", "mov", "avi"] {
            let video = folder.join(format!("tone.{ext}"));
            let mut engine = Engine::start();
            let video_decoder = Arc::new(std::sync::atomic::AtomicBool::new(false));
            let seen = Arc::clone(&video_decoder);
            engine
                .playbin
                .connect("deep-element-added", false, move |values| {
                    let element = values.get(2)?.get::<gst::Element>().ok()?;
                    if element.factory()?.klass().contains("Decoder/Video") {
                        seen.store(true, Ordering::Relaxed);
                    }
                    None
                });
            let output = record_output(&engine.playbin);
            engine.send(PlaybackCommand::PlayQueue(vec![video]));
            engine.wait_until("video audio did not start", |e| {
                !e.errors.is_empty() || output.lock().unwrap().iter().any(|b| b.peak > 0.01)
            });
            assert!(engine.errors.is_empty(), "{ext}: {:?}", engine.errors);
            assert!(!video_decoder.load(Ordering::Relaxed), "{ext}");
            engine.wait_for_playing(0, millis(1000));
        }
    }

    #[test]
    fn video_without_audio_is_skipped_even_during_gapless_preroll() {
        let fixtures = Fixtures::new("video-failure");
        let silent = fixtures.dir.join("silent #2.mkv");
        std::fs::write(&silent, include_bytes!("../analysis/fixtures/silent.webm")).unwrap();
        let first = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/tracks.mkv");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::PlayQueue(vec![
            first.clone(),
            silent.clone(),
        ]));
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_ref(), Some(&silent));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
        assert_eq!(engine.snapshot.current.as_ref(), Some(&first));

        engine.send(PlaybackCommand::PlayQueue(vec![
            silent,
            fixtures.wav("next.wav", 5_000),
        ]));
        assert_eq!(
            engine.wait_for_errors(2).outcome,
            PlaybackErrorOutcome::Skipped
        );
        engine.wait_for_playing(1, millis(5_000));
    }

    #[test]
    fn video_with_unavailable_default_can_play_another_track() {
        let fixtures = Fixtures::new("video-unavailable");
        let path = fixtures.dir.join("unavailable.mkv");
        let mut bytes = include_bytes!("../analysis/fixtures/tracks.mkv").to_vec();
        // Keep the Matroska track entry but name a nonexistent codec.
        let offset = bytes.windows(6).rposition(|id| id == b"A_FLAC").unwrap();
        bytes[offset..offset + 6].copy_from_slice(b"A_NONE");
        std::fs::write(&path, bytes).unwrap();
        let tracks = crate::video::inspect(&path).unwrap();
        assert!(tracks[1].track.default && tracks[1].track.unavailable);
        assert!(!tracks[0].track.unavailable);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::PlayQueue(vec![
            path.clone(),
            fixtures.wav("next.wav", 5_000),
        ]));
        let track_token = engine.wait_for_changes(1).token;
        engine.wait_for_errors(1);
        engine.wait_until("unavailable decoder", |e| {
            e.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(engine.snapshot.current.as_ref(), Some(&path));
        engine.send(PlaybackCommand::SelectAudioTrack {
            track_token,
            number: 1,
        });
        engine.wait_for_changes(2);
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(2000));
        assert_eq!(engine.snapshot.audio_track, 1);
        assert_eq!(engine.errors.len(), 1);
    }

    #[test]
    fn video_audio_switch_keeps_pause_and_repeat_one() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/analysis/fixtures/tracks.mkv");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::PlayQueue(vec![path.clone()]));
        let track_token = engine.wait_for_changes(1).token;
        engine.wait_for_playing(0, millis(3000));
        engine.send(PlaybackCommand::Seek(millis(700)));
        engine.wait_until("seek", |e| !e.seeked.is_empty());
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("paused", |e| e.snapshot.state == PlaybackState::Paused);
        engine.send(PlaybackCommand::ChannelLevels(
            crate::playback::ChannelLevelChange {
                track_token,
                adjustment: Some((0, 12)),
            },
        ));
        engine.wait_until("channel level", |e| !e.snapshot.channel_levels.is_empty());
        engine.send(PlaybackCommand::SelectAudioTrack {
            track_token,
            number: 1,
        });
        let choice = engine.wait_for_changes(2);
        assert!(matches!(choice.kind, TrackChangeKind::AudioTrack));
        assert!(engine.snapshot.channel_levels.is_empty());
        engine.wait_for_playing(0, millis(2000));
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        assert!(
            engine.snapshot.position >= millis(600),
            "{:?}",
            engine.snapshot
        );
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(3), &path, 0, Expect::Gapless);
        assert_eq!(engine.snapshot.audio_track, 1);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn cancelling_stop_after_current_allows_repeat_one_and_ignores_a_late_request() {
        let fixtures = Fixtures::new("cancel-stop-after");
        let a = fixtures.wav("a.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::PlayQueue(vec![a.clone()]));
        let track_token = engine.wait_for_changes(1).token;
        let set = |enabled| PlaybackCommand::SetStopAfterCurrent {
            track_token,
            enabled,
        };
        engine.send(set(true));
        engine.send(PlaybackCommand::Seek(millis(3_900)));
        engine.wait_until("armed seek did not land", |e| {
            e.snapshot.stop_after_current && e.snapshot.seek_landed_serial == 1
        });
        engine.wait_until("the pipeline did not ask for a successor", |e| {
            e.trace.about_to_finish.returned.load(Ordering::SeqCst) > 0
        });
        assert!(engine.prepared.is_empty());
        engine.send(set(false));
        // Once about-to-finish has passed, EOS still picks the replay.
        let replay = engine.wait_for_changes(2);
        assert_eq!(replay.path, a);
        assert!(matches!(replay.kind, TrackChangeKind::Natural));
        assert_ne!(replay.token, track_token);
        engine.send(set(true));
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("replay did not pause", |e| {
            e.snapshot.state == PlaybackState::Paused
        });
        assert!(!engine.snapshot.stop_after_current);
        engine.send(PlaybackCommand::SetStopAfterCurrent {
            track_token: replay.token,
            enabled: true,
        });
        engine.wait_until("paused play was not armed", |e| {
            e.snapshot.stop_after_current
        });
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("did not stop", |e| {
            e.snapshot.state == PlaybackState::Stopped
        });
        assert!(!engine.snapshot.stop_after_current);
    }

    #[test]
    fn stop_after_current_reports_a_failed_track_without_skipping_to_the_next() {
        let fixtures = Fixtures::new("stop-after-error");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::PlayQueue(vec![
            fixtures.wav("a.wav", 5_000),
            fixtures.wav("b.wav", 4_000),
        ]));
        let track_token = engine.wait_for_changes(1).token;
        engine.send(PlaybackCommand::SetStopAfterCurrent {
            track_token,
            enabled: true,
        });
        engine.wait_until("did not arm", |e| e.snapshot.stop_after_current);
        engine.post_shared_error(gst::StreamError::Decode, "injected decoder failure");
        assert_eq!(
            engine.wait_for_errors(1).outcome,
            PlaybackErrorOutcome::Stopped
        );
        assert_eq!(engine.changes.len(), 1);
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert!(!engine.snapshot.stop_after_current);
    }

    #[test]
    fn gapless_successor_becomes_current_when_its_audio_starts() {
        let fixtures = Fixtures::new("commit");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        let started = Instant::now();
        engine.wait_for_window(&b);
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.snapshot.current_queue_index, Some(0));

        let change = engine.wait_for_changes(2);
        assert!(
            started.elapsed() >= millis(3_500),
            "the successor became current {:?} after A started",
            started.elapsed()
        );
        assert_change(&change, &b, 1, Expect::Gapless);
        engine.wait_for_playing(1, millis(4_500));
        assert_eq!(engine.snapshot.track_token, change.token);
        assert_ne!(change.token, engine.changes[0].token);
    }

    #[test]
    fn short_tracks_commit_in_order_with_their_own_durations() {
        // The pipeline reads a short track at once, so the track after it
        // is handed over before the short track is audible.
        let fixtures = Fixtures::new("chain");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 1_200);
        let c = fixtures.wav("c.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.wait_for_playing(1, millis(1_200));
        assert_change(&engine.wait_for_changes(3), &c, 2, Expect::Gapless);
        engine.wait_for_playing(2, millis(4_500));
    }

    #[test]
    fn renamed_staged_track_keeps_its_duration() {
        // C is handed over while B plays, so B's duration comes from its
        // parser, which reports it under the name the pipeline opened.
        let fixtures = Fixtures::new("rename-staged");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 1_200);
        let c = fixtures.wav("c.wav", 4_500);
        let renamed = fixtures.dir.join("renamed b.wav");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_window(&b);
        // Well after the pipeline opened B, before A ends.
        engine.wait_until("the position did not reach 3 s", |engine| {
            engine.snapshot.position >= millis(3_000)
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(0));

        std::fs::rename(&b, &renamed).unwrap();
        engine.send(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
            (b, renamed.clone()),
        ]))));
        assert_change(&engine.wait_for_changes(2), &renamed, 1, Expect::Gapless);
        engine.wait_for_playing(1, millis(1_200));
    }

    #[test]
    fn many_short_tracks_keep_their_durations() {
        // The pipeline reads ahead by time and bytes, not by tracks, so
        // every short track is handed over before the first is audible.
        let fixtures = Fixtures::new("many-short");
        let mut queue = vec![fixtures.wav("a.wav", 4_000)];
        queue.extend((0..15).map(|index| fixtures.wav(&format!("short {index:02}.wav"), 100)));
        queue.push(fixtures.wav("last.wav", 4_500));
        let last = queue.len() - 1;
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(queue.clone()));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_changes(queue.len());
        engine.wait_for_playing(last, millis(4_500));

        for (index, path) in queue.iter().enumerate().take(last).skip(1) {
            let change = &engine.changes[index];
            assert_change(change, path, index, Expect::Gapless);
            let durations: Vec<_> = engine
                .snapshots
                .iter()
                .filter(|snapshot| snapshot.track_token == change.token)
                .map(|snapshot| snapshot.duration)
                .collect();
            assert!(
                !durations.is_empty()
                    && durations
                        .iter()
                        .all(|duration| duration.abs_diff(millis(100)) < millis(20)),
                "row {index}: {durations:?}"
            );
        }
    }

    /// The loudest sample a silenced channel may carry: the probe's ±1 LSB.
    const SILENCED_PEAK: i32 = 1;
    /// The loudest sample of a WAV fixture.
    const HEARD_PEAK: i32 = 8_000;

    impl Engine {
        /// Wait for the snapshot to show these masks, and for the output to
        /// play channels with `heard`: whether each one sounds.
        #[track_caller]
        fn wait_for_mix(
            &mut self,
            peaks: &Mutex<Vec<Vec<i32>>>,
            soloed: u64,
            muted: u64,
            heard: &[bool],
        ) {
            self.wait_until(
                &format!("expected solos {soloed:b}, mutes {muted:b}"),
                |engine| {
                    engine.snapshot.soloed_channels_mask == soloed
                        && engine.snapshot.muted_channels_mask == muted
                },
            );
            peaks.lock().unwrap().clear();
            let matches = |buffer: &Vec<i32>| {
                buffer.len() == heard.len()
                    && buffer.iter().zip(heard).all(|(peak, heard)| {
                        if *heard {
                            *peak == HEARD_PEAK
                        } else {
                            *peak <= SILENCED_PEAK
                        }
                    })
            };
            // Buffers of the last mix may still be on their way.
            self.wait_until(&format!("expected heard channels {heard:?}"), |_| {
                let peaks = peaks.lock().unwrap();
                peaks.len() >= 3 && peaks.iter().rev().take(3).all(matches)
            });
        }
    }

    #[test]
    fn a_dts_cd_rip_plays_its_dts() {
        // Its WAV header tells 16-bit stereo PCM, which would play the DTS
        // stream as noise on two channels.
        let fixtures = Fixtures::new("dts-cd");
        let track = fixtures.dts_cd("a.dts");
        let mut engine = Engine::start();
        let output = record_first_channel(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        // 1.1 s to 1.2 s: 44 whole cycles of the 440 Hz tone, past the
        // silence of the track start and between repeats of the fixture.
        let window = 48_510..52_920;
        let format = (1, 44_100);
        engine.wait_until("1.2 s of output", |_| {
            let output = output.lock().unwrap();
            output.samples.len() >= window.end || output.format.is_some_and(|f| f != format)
        });
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
        let output = output.lock().unwrap();
        assert_eq!(output.format, Some(format));
        let share = crate::raw_audio::tone_share(&output.samples[window], 44_100, 440.0);
        assert!(share > 0.9, "the tone has {share} of the power");
    }

    /// Capture the actual stereo mix. An unconstrained fakesink would
    /// accept the native layout and never exercise the downmix.
    fn mogg_stereo(path: &Path, mix: ChannelMix, channels: usize) -> [Vec<f32>; 2] {
        mogg_at_levels(
            path,
            mix,
            channels,
            &[],
            &[],
            crate::playback::MoggChannelMode::Independent,
        )
    }

    fn mogg_at_levels(
        path: &Path,
        mix: ChannelMix,
        channels: usize,
        levels: &[u8],
        pans: &[i8],
        mogg_mode: crate::playback::MoggChannelMode,
    ) -> [Vec<f32>; 2] {
        gst::init().unwrap();
        let playbin = gst::ElementFactory::make("playbin3").build().unwrap();
        configure_playbin_flags(&playbin);
        let caps = gst::Caps::builder("audio/x-raw")
            .field("format", "F32LE")
            .field("layout", "interleaved")
            .field("channels", 2i32)
            .build();
        let sink = gstreamer_app::AppSink::builder()
            .caps(&caps)
            .sync(false)
            .wait_on_eos(false)
            .build();
        let (tx, _rx) = unbounded();
        let output_mix = Arc::new(OutputMix::default());
        output_mix.store(mix);
        let stage = GainStage::new();
        stage.start_run(
            TrackPick::Other,
            &PlaybackSnapshot {
                current: Some(path.to_owned()),
                mogg_mode,
                channel_levels: levels.into(),
                channel_pans: pans.into(),
                ..PlaybackSnapshot::default()
            },
        );
        let output = build_audio_output_bin(tx, &output_mix, &stage, sink.upcast_ref()).unwrap();
        playbin.set_property("audio-sink", &output);
        playbin.set_property("uri", file_uri(path).unwrap());
        playbin.set_state(gst::State::Playing).unwrap();
        let message = playbin.bus().unwrap().timed_pop_filtered(
            gst::ClockTime::from_seconds(10),
            &[gst::MessageType::Eos, gst::MessageType::Error],
        );
        let mut stereo = [Vec::new(), Vec::new()];
        while let Some(sample) = sink.try_pull_sample(gst::ClockTime::ZERO) {
            let buffer = sample.buffer().unwrap().map_readable().unwrap();
            for frame in buffer.chunks_exact(8) {
                for (out, sample) in stereo.iter_mut().zip(frame.chunks_exact(4)) {
                    out.push(f32::from_le_bytes(sample.try_into().unwrap()));
                }
            }
        }
        playbin.set_state(gst::State::Null).unwrap();
        assert!(
            matches!(
                message.as_ref().map(|m| m.view()),
                Some(gst::MessageView::Eos(_))
            ),
            "{message:?}"
        );
        assert_eq!(
            output_mix.channels.load(Ordering::Relaxed) as usize,
            channels
        );
        stereo
    }

    #[test]
    fn pan_places_independent_stems_without_moving_other_tones() {
        use crate::audio_fixtures::MOGG;
        use crate::playback::MoggChannelMode::{Automatic, Independent};
        let fixtures = Fixtures::new("channel-pan");
        for (channels, bytes) in MOGG {
            let path = fixtures.dir.join(format!("{channels}.mogg"));
            std::fs::write(&path, bytes).unwrap();
            let capture =
                |mode, mix, pans: &[i8]| mogg_at_levels(&path, mix, channels, &[0, 12], pans, mode);
            for mode in [Independent, Automatic] {
                let center = capture(mode, ChannelMix::default(), &[]);
                let pans = [-100, 100, -50];
                let pair = capture(mode, ChannelMix::default(), &pans);
                if mode == Automatic && channels <= 8 {
                    assert_eq!(pair, center);
                    continue;
                }
                // Compare the actual decoded samples. Vorbis can put a little
                // of a fixture tone into the other channels.
                let solo = |soloed| ChannelMix { soloed, muted: 0 };
                let [a, b, c] = [1, 2, 4].map(|mask| capture(mode, solo(mask), &[]));
                let isolated = capture(mode, solo(3), &pans);
                let muted = capture(
                    mode,
                    ChannelMix {
                        soloed: 0,
                        muted: 2,
                    },
                    &pans,
                );
                for frame in 4800..9600 {
                    let close = |x: f32, y: f32| {
                        assert!(
                            (x - y).abs() < 0.00001,
                            "{channels} {mode:?} frame {frame}: {x} vs {y}"
                        )
                    };
                    close(pair[0][frame], center[0][frame] - b[0][frame]);
                    close(
                        pair[1][frame],
                        center[1][frame] - a[1][frame] - 0.5 * c[1][frame],
                    );
                    close(isolated[0][frame], a[0][frame]);
                    close(isolated[1][frame], b[1][frame]);
                    close(muted[0][frame], pair[0][frame]);
                    close(muted[1][frame], pair[1][frame] - b[1][frame]);
                }
            }
        }
    }

    #[test]
    fn channel_levels_scale_only_the_selected_tone_before_stereo_conversion() {
        use crate::audio_fixtures::{MOGG, MOGG_HZ};
        let fixtures = Fixtures::new("channel-levels");
        let amplitude = |side: &[f32], hz: f64| {
            let samples = &side[4800..9600];
            let power = samples.iter().map(|&x| f64::from(x).powi(2)).sum::<f64>();
            (power * crate::raw_audio::tone_share(samples, 48000, hz)).sqrt()
        };
        for (channels, bytes) in MOGG {
            let path = fixtures.dir.join(format!("{channels}.mogg"));
            std::fs::write(&path, bytes).unwrap();
            let original = mogg_stereo(&path, ChannelMix::default(), channels);
            let mut levels = vec![0; channels];
            levels[channels - 1] = 12;
            let adjusted = mogg_at_levels(
                &path,
                ChannelMix::default(),
                channels,
                &levels,
                &[],
                crate::playback::MoggChannelMode::Independent,
            );
            for (before, after) in original.iter().zip(&adjusted) {
                for (i, &hz) in MOGG_HZ[..channels].iter().enumerate() {
                    let expected = if i == channels - 1 {
                        10_f64.powf(-0.3)
                    } else {
                        1.0
                    };
                    let prior = amplitude(before, hz);
                    let actual = amplitude(after, hz);
                    assert!(
                        (actual - expected * prior).abs() < 0.002 + 0.01 * prior,
                        "{channels} channel {i} tone {hz} Hz: {prior} -> {actual}"
                    );
                }
            }
        }
    }

    #[test]
    fn channel_levels_follow_the_source_through_seeks_solos_and_gapless_replays() {
        use crate::playback::ChannelLevelChange;
        let fixtures = Fixtures::new("levels-gapless");
        let a = fixtures.wav_of("four.wav", 4000, WAV_RATE, 4);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), a.clone()]));
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::Play);
        let token = engine.wait_for_changes(1).token;
        let level = |track_token, adjustment| {
            PlaybackCommand::ChannelLevels(ChannelLevelChange {
                track_token,
                adjustment,
            })
        };
        let heard = |engine: &mut Engine, expected: &[i32]| {
            peaks.lock().unwrap().clear();
            engine.wait_until(&format!("levels {expected:?}"), |_| {
                let samples = peaks.lock().unwrap();
                samples.len() >= 3
                    && samples.iter().rev().take(3).all(|p| {
                        p.len() == expected.len()
                            && p.iter().zip(expected).all(|(a, b)| (a - b).abs() <= 1)
                    })
            });
        };
        engine.send(level(token, Some((1, 40))));
        heard(&mut engine, &[8000, 800, 8000, 8000]);
        engine.send(PlaybackCommand::ToggleChannelMute(1));
        heard(&mut engine, &[8000, 0, 8000, 8000]);
        engine.send(PlaybackCommand::ToggleChannelMute(1));
        engine.send(PlaybackCommand::SoloChannel(1));
        heard(&mut engine, &[0, 800, 0, 0]);
        engine.send(PlaybackCommand::SoloChannel(1));
        engine.send(PlaybackCommand::Seek(millis(1500)));
        engine.wait_until("seek", |e| !e.seeked.is_empty());
        heard(&mut engine, &[8000, 800, 8000, 8000]);
        assert_change(&engine.wait_for_changes(2), &a, 0, Expect::Gapless);
        heard(&mut engine, &[8000, 800, 8000, 8000]);
        assert_eq!(&*engine.snapshot.channel_levels, &[0, 40]);
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::Off));
        assert_change(&engine.wait_for_changes(3), &a, 1, Expect::Gapless);
        engine.send(level(token, Some((1, 121))));
        heard(&mut engine, &[8000; 4]);
        assert!(engine.snapshot.channel_levels.is_empty());
        let next = engine.snapshot.track_token;
        engine.send(level(next, Some((2, 121))));
        heard(&mut engine, &[8000, 8000, 0, 8000]);
        engine.send(level(next, None));
        heard(&mut engine, &[8000; 4]);
    }

    #[test]
    fn mogg_stereo_mix_and_solos_keep_source_channel_identity() {
        use crate::audio_fixtures::{MOGG, MOGG_HZ};
        use crate::playback::MoggChannelMode::{Automatic, Independent};
        use crate::raw_audio::tone_share;
        let fixtures = Fixtures::new("mogg-stereo");
        for (channels, bytes) in MOGG {
            let path = fixtures.dir.join(format!("{channels}.mogg"));
            std::fs::write(&path, bytes).unwrap();
            let source = crate::analysis::decode_waveform_window_cancellable(
                &path,
                0,
                0.0,
                0.25,
                12_000,
                &|| false,
            )
            .unwrap();
            for mode in [Independent, Automatic] {
                let capture = |mix| mogg_at_levels(&path, mix, channels, &[], &[], mode);
                let stereo = capture(ChannelMix::default());
                let equal = mode == Independent || channels > 8;
                if equal {
                    // Compare with the decoded mean. Lossy encoding can
                    // change the amplitude of individual tones.
                    for side in &stereo {
                        for (i, &sample) in side.iter().enumerate().take(9600).skip(4800) {
                            assert!(
                                (sample - source.downmix_extrema[2 * i]).abs() < 0.0001,
                                "{channels} {mode:?} frame {i}: {sample} vs {}",
                                source.downmix_extrema[2 * i]
                            );
                        }
                    }
                } else {
                    let ogg = path.with_extension("ogg");
                    std::fs::write(&ogg, bytes).unwrap();
                    assert_eq!(stereo, mogg_stereo(&ogg, ChannelMix::default(), channels));
                    assert!(tone_share(&stereo[1][4800..9600], 48000, MOGG_HZ[0]) < 0.001);
                }
                for (index, &hz) in MOGG_HZ[..channels].iter().enumerate() {
                    let isolated = capture(ChannelMix {
                        soloed: 1 << index,
                        muted: 0,
                    });
                    let heard = |side: &Vec<f32>| tone_share(&side[4800..9600], 48000, hz) > 0.95;
                    assert!(isolated.iter().any(heard), "solo {index} of {channels}");
                    if equal {
                        assert_eq!(isolated[0], isolated[1]);
                    }
                }
                let muted = capture(ChannelMix {
                    muted: 1 << (channels - 1),
                    soloed: 0,
                });
                for side in muted {
                    assert!(tone_share(&side[4800..9600], 48000, MOGG_HZ[channels - 1]) < 0.001);
                }
            }
        }
    }

    #[test]
    fn mogg_layout_follows_live_edits_seeks_repeats_and_gapless_changes() {
        use crate::playback::MoggChannelMode::{Automatic, Independent};
        let fixtures = Fixtures::new("mogg-handover");
        let [_, eight, ten] = crate::audio_fixtures::MOGG.map(|(channels, bytes)| {
            let path = fixtures.dir.join(format!("{channels}.mogg"));
            std::fs::write(&path, bytes).unwrap();
            path
        });
        let mut engine = Engine::start();
        let audio = record_first_channel(&engine.playbin);
        let width = |n| audio.lock().unwrap().format == Some((n, 48_000));
        engine.send(PlaybackCommand::LoadQueue(vec![
            ten,
            eight.clone(),
            eight.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        let pan = |track_token, adjustment| {
            PlaybackCommand::ChannelPans(crate::playback::ChannelPanChange {
                track_token,
                adjustment,
            })
        };
        engine.wait_until("a stereo mix of the ten channels", |e| {
            width(2) && e.snapshot.pan_channels() == 10
        });
        let first = engine.snapshot.track_token;
        engine.send(pan(first, Some((9, -100))));
        engine.wait_until("last stem left", |e| {
            e.snapshot.channel_pans.last() == Some(&-100)
        });
        engine.wait_for_window(&eight);
        let before_seek = engine.snapshots.len();
        engine.send(PlaybackCommand::Seek(millis(600)));
        assert_change(&engine.wait_for_changes(2), &eight, 1, Expect::Gapless);
        assert_eq!(engine.seeked.len(), 1);
        assert!(engine.snapshots[before_seek..]
            .iter()
            .filter(|s| s.track_token == first)
            .all(|s| s.pan_channels() == 10 && s.channel_pans.last() == Some(&-100)));
        engine.wait_until("independent eight channels", |e| {
            e.snapshot.current_queue_index == Some(1) && width(2) && e.snapshot.pan_channels() == 8
        });
        assert!(engine.snapshot.channel_pans.is_empty());
        let token = engine.snapshot.track_token;
        engine.send(pan(first, Some((2, 50))));
        engine.send(pan(token, Some((0, 100))));
        engine.wait_until("only the current edit", |e| {
            *e.snapshot.channel_pans == [100]
        });
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        let auto = PlaybackCommand::SetMoggMode {
            track_token: token,
            mode: Automatic,
        };
        engine.send(auto.clone());
        engine.wait_until("live switch to 7.1", |e| {
            e.snapshot.mogg_mode == Automatic && width(8) && e.snapshot.pan_channels() == 0
        });
        engine.send(PlaybackCommand::Seek(millis(600)));
        assert_change(&engine.wait_for_changes(3), &eight, 1, Expect::Gapless);
        engine.wait_until("7.1 on repeat", |e| {
            e.snapshot.track_token != token && e.snapshot.mogg_mode == Automatic && width(8)
        });
        assert_eq!(&*engine.snapshot.channel_pans, &[100]);
        let repeat = engine.snapshot.track_token;
        engine.send(PlaybackCommand::SetMoggMode {
            track_token: repeat,
            mode: Independent,
        });
        engine.wait_until("pan restored after bypass", |e| {
            e.snapshot.pan_channels() == 8 && width(2)
        });
        assert_eq!(&*engine.snapshot.channel_pans, &[100]);
        engine.send(pan(repeat, None));
        engine.wait_until("centered", |e| e.snapshot.channel_pans.is_empty());
        engine.send(pan(repeat, Some((2, 50))));
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::Off));
        let next = engine.wait_for_changes(4);
        assert_change(&next, &eight, 2, Expect::Gapless);
        // Keep the mixer and keyboard focus in place on the very first snapshot.
        let initial = engine
            .snapshots
            .iter()
            .find(|s| s.track_token == next.token)
            .unwrap();
        assert_eq!(initial.pan_channels(), 8);
        assert!(initial.channel_pans.is_empty());
        engine.send(auto);
        engine.wait_until("new row with identical caps defaults to stems", |e| {
            e.snapshot.current_queue_index == Some(2)
                && e.snapshot.mogg_mode == Independent
                && width(2)
        });
        engine.send(PlaybackCommand::Stop);
        engine.send(PlaybackCommand::SetMoggMode {
            track_token: next.token,
            mode: Automatic,
        });
        engine.wait_until("stopped layout edit", |e| e.snapshot.mogg_mode == Automatic);
        assert_eq!(engine.snapshot.pan_channels(), 0);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn mogg_layout_warning_is_specific_and_bad_streams_still_fail() {
        gst::init().unwrap();
        let vorbis = gst::ElementFactory::make("vorbisdec").build().unwrap();
        let other = gst::ElementFactory::make("identity").build().unwrap();
        let detail = "Using NONE channel layout for more than 8 channels";
        for (src, debug, expected) in [
            (&vorbis, detail, true),
            (&other, detail, false),
            (&vorbis, "invalid header", false),
        ] {
            let message = gst::message::Warning::builder(gst::StreamError::Decode, "decode")
                .src(src)
                .debug(debug)
                .build();
            let gst::MessageView::Warning(warning) = message.view() else {
                unreachable!()
            };
            assert_eq!(vorbis_layout_warning(warning), expected);
        }
        let fixtures = Fixtures::new("damaged-mogg");
        let path = fixtures.dir.join("damaged.mogg");
        // Invalid Vorbis block sizes, with a valid Ogg checksum so the
        // decoder sees the damage rather than losing the page in demux.
        let mut bytes = crate::audio_fixtures::MOGG[2].1.to_vec();
        bytes[56] = 0xff;
        bytes[22..26].fill(0);
        let crc = crate::vorbis_comment_scan::fixtures::ogg_crc(&bytes[..58]);
        bytes[22..26].copy_from_slice(&crc.to_le_bytes());
        std::fs::write(&path, bytes).unwrap();
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![path.clone()]));
        engine.send(PlaybackCommand::Play);
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_ref(), Some(&path));
        assert!(!error.detail.is_empty());
    }

    #[test]
    fn soloed_channels_are_the_ones_the_output_plays() {
        let fixtures = Fixtures::new("two-solos");
        let track = fixtures.wav_of("four.wav", 4_000, WAV_RATE, 4);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_mix(&peaks, 0, 0, &[true; 4]);

        engine.send(PlaybackCommand::SoloChannel(1));
        engine.send(PlaybackCommand::SoloChannel(3));
        engine.wait_for_mix(&peaks, 0b1010, 0, &[false, true, false, true]);

        engine.send(PlaybackCommand::SoloChannel(3));
        engine.wait_for_mix(&peaks, 0b0010, 0, &[false, true, false, false]);

        engine.send(PlaybackCommand::SoloChannel(1));
        engine.wait_for_mix(&peaks, 0, 0, &[true; 4]);
    }

    #[test]
    fn a_muted_channel_stays_silent_while_it_is_soloed() {
        let fixtures = Fixtures::new("mute-and-solo");
        let track = fixtures.wav_of("four.wav", 4_000, WAV_RATE, 4);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.send(PlaybackCommand::ToggleChannelMute(1));
        engine.send(PlaybackCommand::SoloChannel(1));
        engine.send(PlaybackCommand::SoloChannel(3));
        engine.wait_for_mix(&peaks, 0b1010, 0b0010, &[false, false, false, true]);

        engine.send(PlaybackCommand::SoloChannel(1));
        engine.send(PlaybackCommand::SoloChannel(3));
        engine.wait_for_mix(&peaks, 0, 0b0010, &[true, false, true, true]);
    }

    #[test]
    fn a_mute_during_solos_changes_only_its_channel() {
        let fixtures = Fixtures::new("solo-then-mute");
        let track = fixtures.wav_of("four.wav", 4_000, WAV_RATE, 4);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.send(PlaybackCommand::SoloChannel(0));
        engine.send(PlaybackCommand::SoloChannel(1));
        engine.wait_for_mix(&peaks, 0b0011, 0, &[true, true, false, false]);

        engine.send(PlaybackCommand::ToggleChannelMute(1));
        engine.wait_for_mix(&peaks, 0b0011, 0b0010, &[true, false, false, false]);
        engine.send(PlaybackCommand::ToggleChannelMute(1));
        engine.wait_for_mix(&peaks, 0b0011, 0, &[true, true, false, false]);

        engine.send(PlaybackCommand::ToggleChannelMute(3));
        engine.wait_for_mix(&peaks, 0b0011, 0b1000, &[true, true, false, false]);
        engine.send(PlaybackCommand::ToggleChannelMute(3));
        engine.wait_for_mix(&peaks, 0b0011, 0, &[true, true, false, false]);
    }

    /// Plays a four-channel track into a two-channel one: `commands` give
    /// the wide track `soloed` and `muted` channels and its `audible` ones,
    /// and the narrow successor keeps `soloed_after` and plays
    /// `audible_after`.
    fn mix_carries_into_a_narrower_track(
        tag: &str,
        commands: &[PlaybackCommand],
        (soloed, muted, audible): (u64, u64, &[bool]),
        (soloed_after, audible_after): (u64, &[bool]),
    ) {
        let fixtures = Fixtures::new(tag);
        let wide = fixtures.wav_of("wide.wav", 4_000, WAV_RATE, 4);
        let narrow = fixtures.wav_of("narrow.wav", 4_500, WAV_RATE, 2);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![wide, narrow.clone()]));
        engine.send(PlaybackCommand::Play);
        for command in commands {
            engine.send(command.clone());
        }
        engine.wait_for_mix(&peaks, soloed, muted, audible);

        assert_change(&engine.wait_for_changes(2), &narrow, 1, Expect::Gapless);
        engine.wait_for_mix(&peaks, soloed_after, 0, audible_after);
    }

    #[test]
    fn solos_of_channels_the_next_track_lacks_do_not_silence_it() {
        mix_carries_into_a_narrower_track(
            "solo-past-next",
            &[PlaybackCommand::SoloChannel(3)],
            (0b1000, 0, &[false, false, false, true]),
            (0, &[true, true]),
        );
    }

    #[test]
    fn solos_of_channels_the_track_has_stay_through_a_narrower_track() {
        mix_carries_into_a_narrower_track(
            "solo-kept",
            &[
                PlaybackCommand::SoloChannel(1),
                PlaybackCommand::SoloChannel(3),
            ],
            (0b1010, 0, &[false, true, false, true]),
            (0b0010, &[false, true]),
        );
    }

    #[test]
    fn mutes_for_a_wider_track_do_not_silence_the_next_one() {
        mix_carries_into_a_narrower_track(
            "mute-past-next",
            &[
                PlaybackCommand::ToggleChannelMute(0),
                PlaybackCommand::ToggleChannelMute(1),
            ],
            (0, 0b0011, &[false, false, true, true]),
            (0, &[true, true]),
        );
    }

    #[test]
    fn repeat_one_keeps_solos() {
        let fixtures = Fixtures::new("solo-repeat-one");
        let track = fixtures.wav_of("four.wav", 4_000, WAV_RATE, 4);
        let mut engine = Engine::start();
        let peaks = record_channel_peaks(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track.clone()]));
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::Play);
        engine.send(PlaybackCommand::SoloChannel(0));
        engine.send(PlaybackCommand::SoloChannel(2));
        engine.wait_for_mix(&peaks, 0b0101, 0, &[true, false, true, false]);

        assert_change(&engine.wait_for_changes(2), &track, 0, Expect::Gapless);
        engine.wait_for_mix(&peaks, 0b0101, 0, &[true, false, true, false]);
    }

    #[test]
    fn next_inside_the_window_plays_the_following_track() {
        let fixtures = Fixtures::new("next");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        engine.send(PlaybackCommand::Next);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Manual);
        engine.wait_for_playing(1, millis(4_500));
    }

    #[test]
    fn previous_inside_the_window_returns_to_the_previous_track() {
        let fixtures = Fixtures::new("previous");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b, c.clone()]));
        engine.send(PlaybackCommand::PlayAt(1));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&c);
        engine.send(PlaybackCommand::Previous);
        assert_change(&engine.wait_for_changes(3), &a, 0, Expect::Manual);
        engine.wait_for_playing(0, millis(4_000));
    }

    /// Plays A (4 s) into the window of B (4.5 s), with C (3 s) after it
    /// when `then_c`, and sends the edit that `edit` makes of A and B. The
    /// edit changes rows other than the audible track and its staged
    /// successor, so it keeps both: A plays on at row `row`, and B follows
    /// it gaplessly.
    fn an_edit_of_other_rows_keeps_the_audible_track_and_its_successor(
        tag: &str,
        then_c: bool,
        edit: impl FnOnce(&Path, &Path) -> PlaybackCommand,
        row: usize,
    ) {
        let fixtures = Fixtures::new(tag);
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut queue = vec![a.clone(), b.clone()];
        if then_c {
            queue.push(fixtures.wav("c.wav", 3_000));
        }
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(queue));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        let changes = engine.changes.len();
        engine.send(edit(&a, &b));
        // The edit is the engine's next queue command after the load.
        engine.wait_until("the edit was not applied", |engine| {
            engine.snapshot.queue_commands == 2
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(row));
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &b,
            row + 1,
            Expect::Gapless,
        );
        engine.wait_for_playing(row + 1, millis(4_500));
        assert_eq!(engine.cancelled_staging, 0);
    }

    #[test]
    fn removing_another_row_inside_the_window_keeps_the_audible_track() {
        an_edit_of_other_rows_keeps_the_audible_track_and_its_successor(
            "remove-other",
            true,
            |_, _| PlaybackCommand::RemoveAt(2),
            0,
        );
    }

    /// C moves to the top, above the audible track and its successor.
    #[test]
    fn reordering_rows_inside_the_window_keeps_the_audible_track_and_its_successor() {
        an_edit_of_other_rows_keeps_the_audible_track_and_its_successor(
            "reorder-keep",
            true,
            |_, _| PlaybackCommand::ReorderQueue(vec![2, 0, 1]),
            1,
        );
    }

    /// An undo puts a removed row back before the audible track.
    #[test]
    fn restoring_rows_inside_the_window_keeps_the_audible_track_and_its_successor() {
        let fixtures = Fixtures::new("restore-keep-removed");
        let removed = fixtures.wav("removed.wav", 3_000);
        an_edit_of_other_rows_keeps_the_audible_track_and_its_successor(
            "restore-keep",
            false,
            |a, b| PlaybackCommand::RestoreQueue {
                paths: vec![removed, a.to_path_buf(), b.to_path_buf()],
                current: 1,
                play_next: PlayNextRestore::None,
            },
            1,
        );
    }

    /// Undoing an addition sends what Delete of its rows does. When the
    /// rows hold the staged successor, inserted after the audible track or
    /// appended and marked to play next, the handoff is cancelled: the
    /// current track plays on, and the row after it follows gaplessly.
    #[test]
    fn undoing_an_insertion_that_holds_the_staged_successor_plays_on_to_the_next_row() {
        undoing_an_addition_that_holds_the_staged_successor_plays_on_to_the_next_row(false);
    }

    /// The addition appended and marked to play next.
    #[test]
    fn undoing_a_marked_addition_that_holds_the_staged_successor_plays_on_to_the_next_row() {
        undoing_an_addition_that_holds_the_staged_successor_plays_on_to_the_next_row(true);
    }

    fn undoing_an_addition_that_holds_the_staged_successor_plays_on_to_the_next_row(marked: bool) {
        let fixtures = Fixtures::new(if marked {
            "undo-add-marked"
        } else {
            "undo-add-inserted"
        });
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 3_000);
        let d = fixtures.wav("d.wav", 3_500);
        let c = fixtures.wav("c.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&c);
        // Added as the bridge sends it, then undone as the bridge sends
        // the undo.
        let undo = if marked {
            engine.send(PlaybackCommand::AddToQueue(vec![b.clone(), d]));
            engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
            vec![2, 3]
        } else {
            engine.send(PlaybackCommand::InsertIntoQueue {
                at: 1,
                paths: vec![b.clone(), d],
            });
            vec![1, 2]
        };
        engine.wait_until("the added row was not staged", |engine| {
            engine.cancelled_staging == 1 && engine.prepared.last() == Some(&b)
        });
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::RemoveMany(undo));
        engine.wait_until("the staged addition was not cancelled", |engine| {
            engine.cancelled_staging == 2
        });
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        assert!(engine.snapshot.play_next.is_empty(), "marked: {marked}");
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &c,
            1,
            Expect::Gapless,
        );
        engine.wait_for_playing(1, millis(4_500));
    }

    /// Play Next from the library while the next row is staged, as the
    /// bridge sends it: the tracks are appended and marked in one edit. The
    /// staged successor no longer follows and is dropped; the added rows
    /// follow the current track gaplessly in their order, the second a copy
    /// of the file that was staged.
    #[test]
    fn tracks_added_and_marked_while_a_successor_is_staged_play_next_in_their_order() {
        let fixtures = Fixtures::new("play-next-added");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let d = fixtures.wav("d.wav", 3_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone(), c]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::AddToQueuePlayNext(vec![
            d.clone(),
            b.clone(),
        ]));
        engine.wait_until("the staged successor was not cancelled", |engine| {
            engine.cancelled_staging == 1 && *engine.snapshot.play_next == [3, 4]
        });
        assert_eq!(engine.snapshot.queue_commands, 2);
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &d,
            3,
            Expect::Gapless,
        );
        engine.wait_for_playing(3, millis(3_000));
        assert_eq!(*engine.snapshot.play_next, [4]);
        assert_change(
            &engine.wait_for_changes(changes + 2),
            &b,
            4,
            Expect::Gapless,
        );
        engine.wait_for_playing(4, millis(4_500));
        assert!(engine.snapshot.play_next.is_empty());
    }

    /// Tracks added and marked as the last track ends play once each, in
    /// their order: the first added row is marked as it is added, so it
    /// cannot start unmarked and then be marked to play again.
    #[test]
    fn tracks_added_and_marked_as_the_last_track_ends_play_once_each() {
        let fixtures = Fixtures::new("play-next-added-at-end");
        let a = fixtures.wav("a.wav", 2_000);
        let b = fixtures.wav("b.wav", 1_500);
        let c = fixtures.wav("c.wav", 1_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the last track did not near its end", |engine| {
            engine.snapshot.position >= Duration::from_millis(1_600)
        });
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::AddToQueuePlayNext(vec![
            b.clone(),
            c.clone(),
        ]));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &b,
            1,
            Expect::Automatic,
        );
        assert_change(
            &engine.wait_for_changes(changes + 2),
            &c,
            2,
            Expect::Automatic,
        );
        engine.wait_until("the queue did not end", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(engine.changes.len(), changes + 2, "{:?}", engine.changes);
        assert!(engine.snapshot.play_next.is_empty());
    }

    /// Stop keeps the marks, and marking rows while stopped gives the
    /// stopped track no row: Play starts it again, and the marked row
    /// follows it.
    #[test]
    fn stop_keeps_the_marks_and_marking_while_stopped_leaves_the_track_stopped() {
        let fixtures = Fixtures::new("play-next-stopped");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b, c.clone()]));
        engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
                && engine.snapshot.current_queue_index.is_none()
        });
        assert_eq!(*engine.snapshot.play_next, [2]);
        engine.send(PlaybackCommand::TogglePlayNext(vec![1]));
        engine.wait_until("row 1 was not marked", |engine| {
            *engine.snapshot.play_next == [2, 1]
        });
        assert_eq!(engine.snapshot.current_queue_index, None);
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        // Every edit is answered with a snapshot that counts it, also one
        // that changes nothing else it reports, so the bridge can take the
        // marks of a snapshot from after its edits.
        while engine.events.try_recv().is_ok() {}
        engine.send(PlaybackCommand::AddToQueue(vec![
            fixtures.wav("d.wav", 1_000)
        ]));
        let deadline = Instant::now() + TIMEOUT;
        loop {
            let event = engine
                .events
                .recv_timeout(deadline.saturating_duration_since(Instant::now()))
                .expect("the append was not answered");
            if let PlaybackEvent::Snapshot(snapshot) = &event {
                if snapshot.queue_commands == 4 {
                    break;
                }
            }
            engine.record(event);
        }
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &c,
            2,
            Expect::Gapless,
        );
        assert_eq!(*engine.snapshot.play_next, [1]);
    }

    /// A staged marked row stays staged while other rows are marked, and
    /// is dropped once it is unmarked; Repeat-One then plays the next
    /// marked row rather than the current track again.
    #[test]
    fn a_staged_marked_row_stays_while_others_are_marked_and_goes_when_unmarked() {
        let fixtures = Fixtures::new("play-next-unmark");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);
        let c = fixtures.wav("c.wav", 4_500);
        let d = fixtures.wav("d.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b,
            c.clone(),
            d.clone(),
        ]));
        engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&c);
        engine.send(PlaybackCommand::TogglePlayNext(vec![3]));
        engine.wait_until("row 3 was not marked", |engine| {
            *engine.snapshot.play_next == [2, 3]
        });
        assert_eq!(engine.cancelled_staging, 0);
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
        engine.wait_until("the staged marked row was not cancelled", |engine| {
            engine.cancelled_staging == 1 && *engine.snapshot.play_next == [3]
        });
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &d,
            3,
            Expect::Gapless,
        );
        engine.wait_for_playing(3, millis(5_000));
        assert!(engine.snapshot.play_next.is_empty());
    }

    /// Marking a row that holds the file of the staged successor, so that it
    /// plays next instead, keeps the handoff: the marked row follows
    /// gaplessly, and Previous goes back to the row before.
    #[test]
    fn marking_another_row_with_the_staged_file_keeps_it_staged() {
        let fixtures = Fixtures::new("play-next-same-file");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            b.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
        engine.wait_until("row 2 was not marked", |engine| {
            *engine.snapshot.play_next == [2]
        });
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &b,
            2,
            Expect::Gapless,
        );
        engine.wait_for_playing(2, millis(4_500));
        assert_eq!(engine.cancelled_staging, 0, "the handoff was cancelled");
        engine.send(PlaybackCommand::Previous);
        assert_change(&engine.wait_for_changes(changes + 2), &a, 0, Expect::Manual);
    }

    /// Of two marked rows that hold the same file, removing the staged
    /// first one stages the second; an undo that puts the first back keeps
    /// the handoff, and the first plays. Unmarked, the second then follows
    /// in order, and Previous goes back to the first.
    #[test]
    fn an_undo_that_puts_back_a_marked_copy_of_the_staged_file_keeps_the_handoff() {
        let fixtures = Fixtures::new("play-next-undo-copy");
        let a = fixtures.wav("a.wav", 6_000);
        let x = fixtures.wav("x.wav", 3_000);
        let b = fixtures.wav("b.wav", 4_500);
        let rows = vec![a, x, b.clone(), b.clone()];
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(rows.clone()));
        engine.send(PlaybackCommand::TogglePlayNext(vec![2, 3]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        engine.send(PlaybackCommand::RemoveAt(2));
        engine.wait_until("the second copy was not staged", |engine| {
            engine.cancelled_staging == 1
                && engine.prepared.iter().filter(|path| **path == b).count() == 2
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::RestoreQueue {
            paths: rows,
            current: 0,
            play_next: PlayNextRestore::Reinserted {
                rows: vec![2],
                before: vec![2, 3],
            },
        });
        engine.wait_until("the marks did not come back", |engine| {
            *engine.snapshot.play_next == [2, 3]
        });
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &b,
            2,
            Expect::Gapless,
        );
        engine.wait_for_playing(2, millis(4_500));
        assert_eq!(
            engine.cancelled_staging, 1,
            "the undo cancelled the handoff"
        );
        engine.send(PlaybackCommand::TogglePlayNext(vec![3]));
        engine.wait_until("row 3 was not unmarked", |engine| {
            engine.snapshot.play_next.is_empty()
        });
        assert_change(
            &engine.wait_for_changes(changes + 2),
            &b,
            3,
            Expect::Gapless,
        );
        engine.wait_for_playing(3, millis(4_500));
        engine.send(PlaybackCommand::Previous);
        assert_change(&engine.wait_for_changes(changes + 3), &b, 2, Expect::Manual);
    }

    /// Marking the staged successor that follows anyway, the next row in
    /// the queue's order or, with Repeat-One, the current track again, and
    /// unmarking it, keeps it staged in the pipeline: it follows gaplessly,
    /// unmarked as it starts, and then the queue's order goes on.
    #[test]
    fn marking_or_unmarking_a_staged_next_row_keeps_it_staged() {
        marking_or_unmarking_a_staged_successor_that_follows_anyway_keeps_it_staged(false);
    }

    /// [`marking_or_unmarking_a_staged_next_row_keeps_it_staged`] with a
    /// Repeat-One replay staged.
    #[test]
    fn marking_or_unmarking_a_staged_repeat_one_replay_keeps_it_staged() {
        marking_or_unmarking_a_staged_successor_that_follows_anyway_keeps_it_staged(true);
    }

    fn marking_or_unmarking_a_staged_successor_that_follows_anyway_keeps_it_staged(
        repeat_one: bool,
    ) {
        let fixtures = Fixtures::new(&format!("play-next-keep-staged-{repeat_one}"));
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        engine.case = Some(format!("Repeat-One {repeat_one}"));
        if repeat_one {
            engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        }
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        let (successor, row, duration) = if repeat_one {
            (&a, 0, 4_000)
        } else {
            (&b, 1, 4_500)
        };
        engine.wait_for_settled_window(successor);
        let changes = engine.changes.len();
        for marks in [vec![row], Vec::new(), vec![row]] {
            engine.send(PlaybackCommand::TogglePlayNext(vec![row]));
            engine.wait_until("the marks did not change", |engine| {
                *engine.snapshot.play_next == *marks
            });
        }
        assert_change(
            &engine.wait_for_changes(changes + 1),
            successor,
            row,
            Expect::Gapless,
        );
        engine.wait_for_playing(row, millis(duration));
        assert!(engine.snapshot.play_next.is_empty());
        assert_eq!(engine.cancelled_staging, 0, "the handoff was cancelled");
        if !repeat_one {
            assert_change(
                &engine.wait_for_changes(changes + 2),
                &c,
                2,
                Expect::Gapless,
            );
        }
        assert_eq!(engine.cancelled_staging, 0, "the handoff was cancelled");
    }

    /// With shuffle on and repeat off, plays a queue of three tracks until
    /// the shuffle has staged the first track's successor in the pipeline.
    /// Returns the queue, the row playing and the row staged.
    fn shuffled_queue_with_a_staged_pick(
        engine: &mut Engine,
        fixtures: &Fixtures,
    ) -> (Vec<PathBuf>, usize, usize) {
        let queue = vec![
            fixtures.wav("a.wav", 4_000),
            fixtures.wav("b.wav", 4_500),
            fixtures.wav("c.wav", 5_000),
        ];
        engine.send(PlaybackCommand::SetShuffle(true));
        engine.send(PlaybackCommand::LoadQueue(queue.clone()));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("no successor was staged", |engine| {
            engine.snapshot.state == PlaybackState::Playing && !engine.prepared.is_empty()
        });
        let staged = queue
            .iter()
            .position(|path| *path == engine.prepared[0])
            .expect("a queued track was staged");
        engine.wait_for_settled_window(&queue[staged]);
        let first = engine.snapshot.current_queue_index.expect("a row plays");
        assert_ne!(first, staged);
        (queue, first, staged)
    }

    /// The rest of a shuffled round of three tracks after `played`: the
    /// track left plays gaplessly after the current one, then playback
    /// stops, as the round with repeat off has no more tracks.
    fn finish_round(engine: &mut Engine, queue: &[PathBuf], played: [usize; 2], changes: usize) {
        let left = (0..queue.len())
            .find(|row| !played.contains(row))
            .expect("a row is left");
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &queue[left],
            left,
            Expect::Gapless,
        );
        engine.wait_until("playback did not stop after the round", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(engine.changes.len(), changes + 1, "{:?}", engine.changes);
    }

    /// Play Next from the library during the last track of a shuffled
    /// round adds one more track to the round, then playback stops (#1100).
    #[test]
    fn play_next_appended_during_the_last_shuffle_pick_ends_the_round() {
        let fixtures = Fixtures::new("shuffle-append");
        let queue = [
            fixtures.wav("a.wav", 4_000),
            fixtures.wav("b.wav", 4_000),
            fixtures.wav("c.wav", 1_000),
        ];
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetShuffle(true));
        engine.send(PlaybackCommand::LoadQueue(queue[..2].to_vec()));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(1), &queue[0], 0, Expect::Manual);
        assert_change(&engine.wait_for_changes(2), &queue[1], 1, Expect::Gapless);
        engine.send(PlaybackCommand::AddToQueuePlayNext(vec![queue[2].clone()]));
        finish_round(&mut engine, &queue, [0, 1], 2);
        assert!(engine.snapshot.play_next.is_empty());
    }

    /// Find in Queue's Enter: a jump to a row, with shuffle on, while a
    /// shuffle pick is staged, plays the row at once and drops the pick
    /// staged for the track before. The round goes on: the next pick is
    /// the row that has not played, and the round then ends.
    #[test]
    fn a_jump_to_a_row_with_shuffle_on_drops_the_staged_pick_and_keeps_the_round() {
        let fixtures = Fixtures::new("jump-to-shuffled");
        let mut engine = Engine::start();
        let (queue, first, staged) = shuffled_queue_with_a_staged_pick(&mut engine, &fixtures);
        let target = (0..queue.len())
            .find(|row| *row != first && *row != staged)
            .expect("a row that is neither");
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::JumpTo(target));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &queue[target],
            target,
            Expect::Manual,
        );
        assert!(engine.snapshot.shuffle_enabled);
        finish_round(&mut engine, &queue, [first, target], changes + 1);
    }

    /// Find in Queue's Ctrl+Enter: marking a row to play next, with shuffle
    /// on, while a shuffle pick is staged, drops the pick; the marked row
    /// follows the current track gaplessly and counts as played for the
    /// round.
    #[test]
    fn marking_a_row_with_shuffle_on_drops_the_staged_pick_and_keeps_the_round() {
        let fixtures = Fixtures::new("mark-shuffled");
        let mut engine = Engine::start();
        let (queue, first, staged) = shuffled_queue_with_a_staged_pick(&mut engine, &fixtures);
        let target = (0..queue.len())
            .find(|row| *row != first && *row != staged)
            .expect("a row that is neither");
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::TogglePlayNext(vec![target]));
        engine.wait_until("the staged pick was not cancelled", |engine| {
            engine.cancelled_staging == 1 && *engine.snapshot.play_next == [target]
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(first));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &queue[target],
            target,
            Expect::Gapless,
        );
        finish_round(&mut engine, &queue, [first, target], changes + 1);
    }

    /// Rows an undo puts back keep the engine's own copy of a file queued
    /// twice, though the row the bridge names, sent before it heard where
    /// the engine went, holds the other copy.
    #[test]
    fn rows_put_back_keep_the_playing_copy_of_a_repeated_track() {
        let fixtures = Fixtures::new("restore-repeated");
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 3_000);
        let c = fixtures.wav("c.wav", 3_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            a.clone(),
            c.clone(),
        ]));
        engine.send(PlaybackCommand::StartAt(1));
        engine.wait_for_playing(1, millis(6_000));
        let changes = engine.changes.len();
        engine.send(PlaybackCommand::RestoreQueue {
            paths: vec![b, a.clone(), a.clone(), c],
            current: 1,
            play_next: PlayNextRestore::Reinserted {
                rows: vec![0],
                before: Vec::new(),
            },
        });
        engine.wait_until("the playing A did not keep its row", |engine| {
            engine.snapshot.current_queue_index == Some(2)
        });
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        assert_eq!(engine.changes.len(), changes, "the track was not changed");
    }

    /// The engine's side of an undo and a redo of a replacement: two
    /// restores in a row, with the rows the bridge would send. Which rows
    /// the bridge sends is covered by its own tests.
    #[test]
    fn an_undone_and_redone_replacement_stops_at_the_current_row_of_each_queue() {
        let fixtures = Fixtures::new("restore-redo");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);
        let c = fixtures.wav("c.wav", 4_000);
        let d = fixtures.wav("d.wav", 4_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        engine.wait_until("A did not start", |engine| {
            engine.snapshot.state == PlaybackState::Playing
        });
        // An undo of the replacement that queued A and B, while A plays,
        // brings back C and D, at D, which was current.
        engine.send(PlaybackCommand::RestoreQueue {
            paths: vec![c.clone(), d.clone()],
            current: 1,
            play_next: PlayNextRestore::None,
        });
        engine.wait_until("the undo did not stop at its current row", |engine| {
            engine.snapshot.current.as_deref() == Some(d.as_path())
                && engine.snapshot.state == PlaybackState::Stopped
        });
        // Its redo brings back A and B, at A, which was current before the
        // undo, without starting playback.
        engine.send(PlaybackCommand::RestoreQueue {
            paths: vec![a.clone(), b],
            current: 0,
            play_next: PlayNextRestore::None,
        });
        engine.wait_until("the redo did not stop at its current row", |engine| {
            engine.snapshot.current.as_deref() == Some(a.as_path())
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
    }

    /// Loads `loaded` of the tracks a (4 s), b (4.5 s) and c (5 s) and plays
    /// into the window of the second, then sends the edit that `edit` makes
    /// of their paths. The staged successor no longer follows and is
    /// cancelled once `edited` holds for the snapshot: the audible track
    /// plays on, and `next` follows it gaplessly at row `next_row`. Returns
    /// the fixtures, which the tracks live as long as, and the engine.
    fn a_queue_edit_drops_the_staged_successor(
        tag: &str,
        loaded: &str,
        edit: impl FnOnce(&[PathBuf; 3]) -> PlaybackCommand,
        edited: impl Fn(&PlaybackSnapshot) -> bool,
        (next, next_row): (char, usize),
    ) -> (Fixtures, Engine) {
        let fixtures = Fixtures::new(tag);
        let durations = [4_000, 4_500, 5_000];
        let paths = [0, 1, 2].map(|row| {
            let name = char::from(b'a' + row);
            fixtures.wav(&format!("{name}.wav"), durations[usize::from(row)])
        });
        let track = |name: char| usize::from(u8::try_from(name).unwrap() - b'a');
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(
            loaded
                .chars()
                .map(|name| paths[track(name)].clone())
                .collect(),
        ));
        engine.send(PlaybackCommand::Play);
        let second = loaded.chars().nth(1).expect("a second track");
        engine.wait_for_settled_window(&paths[track(second)]);
        let changes = engine.changes.len();
        engine.send(edit(&paths));
        engine.wait_until("the staged successor was not cancelled", |engine| {
            engine.cancelled_staging == 1 && edited(&engine.snapshot)
        });
        assert_eq!(engine.snapshot.current.as_deref(), Some(paths[0].as_path()));
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        assert_change(
            &engine.wait_for_changes(changes + 1),
            &paths[track(next)],
            next_row,
            Expect::Gapless,
        );
        engine.wait_for_playing(next_row, millis(durations[track(next)].into()));
        (fixtures, engine)
    }

    #[test]
    fn a_row_moved_after_the_audible_track_is_staged_next() {
        let (_fixtures, _engine) = a_queue_edit_drops_the_staged_successor(
            "reorder-next",
            "acb",
            |_| PlaybackCommand::ReorderQueue(vec![0, 2, 1]),
            |_| true,
            ('b', 1),
        );
    }

    #[test]
    fn a_row_inserted_after_the_audible_track_is_staged_next() {
        let (_fixtures, _engine) = a_queue_edit_drops_the_staged_successor(
            "insert-next",
            "ac",
            |[_, b, _]| PlaybackCommand::InsertIntoQueue {
                at: 1,
                paths: vec![b.clone()],
            },
            |_| true,
            ('b', 1),
        );
    }

    #[test]
    fn restoring_a_row_after_the_audible_track_stages_it_next() {
        let (_fixtures, _engine) = a_queue_edit_drops_the_staged_successor(
            "restore-between",
            "ac",
            |[a, b, c]| PlaybackCommand::RestoreQueue {
                paths: vec![a.clone(), b.clone(), c.clone()],
                current: 0,
                play_next: PlayNextRestore::None,
            },
            |_| true,
            ('b', 1),
        );
    }

    #[test]
    fn removing_the_staged_successor_plays_the_next_one_after_the_audible_track() {
        let (_fixtures, engine) = a_queue_edit_drops_the_staged_successor(
            "remove-successor",
            "abc",
            |_| PlaybackCommand::RemoveAt(1),
            |_| true,
            ('c', 1),
        );
        // The removed track never played.
        assert!(!engine
            .snapshots
            .iter()
            .any(|snapshot| snapshot.duration.abs_diff(millis(4_500)) < millis(100)));
    }

    /// Marking a row while its successor in the queue's order is staged
    /// and handed to the pipeline drops that successor through the
    /// cancellation of a different successor: the current track plays on,
    /// and the marked row follows it gaplessly, unmarked as it starts.
    #[test]
    fn marking_a_row_drops_a_staged_successor_that_no_longer_follows() {
        let (_fixtures, engine) = a_queue_edit_drops_the_staged_successor(
            "play-next-mark",
            "abc",
            |_| PlaybackCommand::TogglePlayNext(vec![2]),
            |snapshot| *snapshot.play_next == [2],
            ('c', 2),
        );
        assert!(engine.snapshot.play_next.is_empty());
        assert_eq!(engine.snapshot.queue_commands, 2);
    }

    #[test]
    fn restoring_a_queue_without_the_playing_track_stops_at_its_current_row() {
        let fixtures = Fixtures::new("restore-stop");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let replacement = fixtures.wav("replacement.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![replacement]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(5_000));
        // The undo of a replacement: the replacement plays, and is not in
        // the queue that comes back.
        engine.send(PlaybackCommand::RestoreQueue {
            paths: vec![a, b.clone()],
            current: 1,
            play_next: PlayNextRestore::None,
        });
        engine.wait_until("the restored current track was not loaded", |engine| {
            engine.snapshot.current.as_deref() == Some(b.as_path())
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
        // It stays stopped; Play starts the restored current track.
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(1, millis(4_500));
    }

    #[test]
    fn stop_then_play_inside_the_window_restarts_the_stopped_track() {
        let fixtures = Fixtures::new("stop-play");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        engine.send(PlaybackCommand::Stop);
        engine.send(PlaybackCommand::Play);
        let replayed = Instant::now();
        engine.wait_for_playing(0, millis(4_000));
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));

        let change = engine.wait_for_changes(2);
        assert!(
            replayed.elapsed() >= millis(3_500),
            "the successor became current {:?} after the replay",
            replayed.elapsed()
        );
        assert_change(&change, &b, 1, Expect::Gapless);
    }

    #[test]
    fn seek_inside_the_window_stays_on_the_audible_track() {
        seek_inside_the_window_stays_on_the_audible_track_of(false);
    }

    #[test]
    fn seek_inside_the_window_of_a_flac_track_stays_on_the_audible_track() {
        seek_inside_the_window_stays_on_the_audible_track_of(true);
    }

    fn seek_inside_the_window_stays_on_the_audible_track_of(flac: bool) {
        let fixtures = Fixtures::new(if flac { "located-window" } else { "seek" });
        let a = fixtures.wav_or_flac(flac, "a", 4_000);
        let b = fixtures.wav_or_flac(flac, "b", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        // A FLAC seek restarts the track, whose new run takes it.
        engine.send(PlaybackCommand::Seek(millis(500)));
        let sought = Instant::now();
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        assert!(
            sought.elapsed() >= millis(3_000),
            "the successor became current {:?} after the seek {:?}",
            sought.elapsed(),
            engine.seeked
        );
        assert_eq!(engine.seeked.len(), 1, "{:?}", engine.seeked);
    }

    #[test]
    fn stopped_track_is_not_seekable_and_plays_from_its_start() {
        let fixtures = Fixtures::new("stopped-seek");
        let a = fixtures.wav("a.wav", 6_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Seek(millis(3_000)));
        engine.wait_until("the seek was not acknowledged", |engine| {
            engine.snapshot.seek_serial == 1
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        assert_eq!(engine.snapshot.position, Duration::ZERO);
        assert_eq!(engine.snapshot.seek_landed_serial, 0);
        assert!(engine.seeked.is_empty());

        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(6_000));
        engine.wait_until("the position did not advance", |engine| {
            engine.snapshot.position > Duration::ZERO
        });
        assert!(
            engine.snapshot.position < millis(1_500),
            "{:?}",
            engine.snapshot
        );
        assert!(engine.seeked.is_empty());

        // Paused, the track is seekable, and Play goes on from there.
        engine.send(PlaybackCommand::Pause);
        engine.send(PlaybackCommand::Seek(millis(3_000)));
        engine.wait_until("the second seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 2
        });
        assert_eq!(engine.seeked.len(), 1);
        assert!(
            engine.seeked[0].abs_diff(millis(3_000)) < millis(50),
            "{:?}",
            engine.seeked
        );
        assert_eq!(engine.snapshot.position, engine.seeked[0]);
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 3.3 s", |engine| {
            engine.snapshot.position >= millis(3_300)
        });
        assert!(
            engine.snapshot.position < millis(4_500),
            "{:?}",
            engine.snapshot
        );
    }

    #[test]
    fn seek_lands_where_the_audio_it_plays_is() {
        // Without the accurate flag, the MP3 parser estimates where the
        // target is from the bitrate and labels the audio found there with
        // the target time: the playhead would show the target while the
        // audio comes from elsewhere.
        assert_mp3_playback();
        let fixtures = Fixtures::new("seek-landing");
        let track = fixtures.marked_mp3("marked.mp3");
        let mut engine = Engine::start();
        let heard = listen_for_sound(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.3 s", |engine| {
            engine.snapshot.position >= millis(300)
        });
        assert_eq!(*heard.lock().unwrap(), None);

        let target = MARKER_AT - millis(400);
        engine.send(PlaybackCommand::Seek(target));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 1
        });
        assert_eq!(engine.seeked.len(), 1);
        let landing = engine.seeked[0];
        assert!(
            landing.abs_diff(target) < millis(50),
            "landed at {landing:?}"
        );
        let landed = engine
            .snapshots
            .iter()
            .find(|snapshot| snapshot.seek_landed_serial == 1)
            .unwrap();
        assert_eq!(landed.position, landing);

        engine.wait_until(
            &format!("the tone at {MARKER_AT:?} was not heard after seeking to {target:?}"),
            |_| heard.lock().unwrap().is_some(),
        );
        let heard_at = heard.lock().unwrap().unwrap();
        // Within a frame or two: the tone's first frame refers to audio
        // before it.
        assert!(
            heard_at.abs_diff(MARKER_AT) < millis(100),
            "the tone at {MARKER_AT:?} plays at {heard_at:?}"
        );
    }

    #[test]
    fn seeks_that_wait_for_the_pipeline_land_only_at_the_last_target() {
        let fixtures = Fixtures::new("seek-burst");
        let a = fixtures.wav("a.wav", 8_000);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.wait_until("the position did not reach 0.2 s", |runtime| {
            runtime.snapshot.position >= millis(200)
        });
        let before = engine.runtime.snapshot.position;
        let _ = engine.events.try_iter().count();

        // The first seek is in flight when the others arrive; they replace
        // each other while they wait.
        for target in [1_000, 2_000, 5_000, 3_000] {
            engine
                .runtime
                .apply_command(PlaybackCommand::Seek(millis(target)));
        }
        assert_eq!(
            engine.runtime.seek_in_flight.map(|seek| seek.serial),
            Some(1)
        );
        assert_eq!(
            engine.runtime.queued_seek,
            Some(SeekTarget {
                position: millis(3_000),
                serial: 4,
                cue: false,
            })
        );
        // The position stands where the first seek found it.
        let held = engine.runtime.snapshot.clone();
        assert!(!held.position_advancing, "{held:?}");
        assert!(held.position >= before, "{held:?}");
        engine.wait_until("the seeks were not acknowledged", |runtime| {
            runtime.snapshot.seek_serial == 4
        });
        assert!(!engine.runtime.seek_pending());

        let events: Vec<_> = engine.events.try_iter().collect();
        let seeked: Vec<_> = events
            .iter()
            .filter_map(|event| match event {
                PlaybackEvent::Seeked { position } => Some(*position),
                _ => None,
            })
            .collect();
        assert_eq!(seeked.len(), 1, "{seeked:?}");
        assert!(seeked[0].abs_diff(millis(3_000)) < millis(50), "{seeked:?}");
        // No snapshot shows where an earlier seek landed.
        for event in &events {
            if let PlaybackEvent::Snapshot(snapshot) = event {
                assert!(
                    snapshot.position == held.position || snapshot.position >= seeked[0],
                    "{snapshot:?}"
                );
                assert!(snapshot.seek_landed_serial == 0 || snapshot.seek_landed_serial == 4);
            }
        }
        assert_eq!(engine.runtime.snapshot.seek_landed_serial, 4);
    }

    #[test]
    fn seek_in_flac_without_a_seek_table_lands_on_its_sample_without_reading_up_to_it() {
        let fixtures = Fixtures::new("located-seek");
        let track = fixtures.marked_flac("marked.flac");
        let file_len = std::fs::metadata(&track).unwrap().len();
        let mut engine = Engine::start();
        let received = count_received_bytes(&engine.playbin, "flacparse");
        let seeks = record_seeks(&engine.playbin, "flacparse");
        let rendered = record_rendered(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.3 s", |engine| {
            engine.snapshot.position >= millis(300)
        });

        // Far past what the parser has read: an accurate seek alone would
        // read every frame up to the target.
        let target = MARKED_FLAC_CLICK - millis(200);
        let read_before = received.load(Ordering::Relaxed);
        let rendered_before = rendered.lock().unwrap().len();
        seeks.lock().unwrap().clear();
        engine.send(PlaybackCommand::Seek(target));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 1
        });
        let read = received.load(Ordering::Relaxed) - read_before;
        let up_to_target = file_len * u64::try_from(target.as_millis()).unwrap()
            / u64::from(MARKED_FLAC_LENGTH_SECONDS * 1_000);
        assert!(
            read < up_to_target / 4,
            "the seek read {read} bytes; the file holds {up_to_target} up to the target"
        );

        // One accurate seek, which starts from the located frame.
        assert_eq!(
            *seeks.lock().unwrap(),
            [(gst::SeekFlags::FLUSH | gst::SeekFlags::ACCURATE, target)]
        );

        // One landing, at the target, which no snapshot preceded. (The
        // samples that play tell how accurate it is.)
        assert_eq!(engine.seeked.len(), 1, "{:?}", engine.seeked);
        assert!(
            engine.seeked[0].abs_diff(target) < millis(50),
            "landed at {:?}",
            engine.seeked
        );
        for snapshot in &engine.snapshots {
            assert!(
                snapshot.position < millis(3_000) || snapshot.position >= engine.seeked[0],
                "{snapshot:?}"
            );
        }

        engine.wait_until("the click was not heard", |_| {
            rendered.lock().unwrap()[rendered_before..]
                .iter()
                .any(|buffer| buffer.loud_at.is_some())
        });
        let rendered = rendered.lock().unwrap()[rendered_before..].to_vec();
        // Playback goes on at the target's sample (one is 21 µs long), and
        // nothing between the old position and the target plays.
        let after_seek: Vec<_> = rendered
            .iter()
            .filter(|buffer| buffer.stream_time >= millis(3_000))
            .collect();
        assert!(
            after_seek[0].stream_time.abs_diff(target) < Duration::from_micros(21),
            "playback went on at {:?} after the seek to {target:?}",
            after_seek[0]
        );
        for buffer in &after_seek {
            assert!(
                buffer.stream_time >= after_seek[0].stream_time,
                "{buffer:?} played after the seek to {target:?}"
            );
        }
        let heard = rendered.iter().find_map(|buffer| buffer.loud_at).unwrap();
        // To the sample: one is 21 µs long.
        assert!(
            heard.abs_diff(MARKED_FLAC_CLICK) < Duration::from_micros(21),
            "the click at {MARKED_FLAC_CLICK:?} played at {heard:?}"
        );
    }

    #[test]
    fn seek_near_the_end_of_a_flac_track_keeps_its_successor_gapless() {
        let fixtures = Fixtures::new("located-end");
        let a = fixtures.flac("a.flac", 6_000);
        let b = fixtures.flac("b.flac", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.3 s", |engine| {
            engine.snapshot.position >= millis(300)
        });
        // The pipeline reads to the end of the track while the seek is
        // located, and asks for the successor only after it.
        engine.send(PlaybackCommand::Seek(millis(5_700)));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        assert_eq!(engine.seeked.len(), 1, "{:?}", engine.seeked);
        assert!(
            engine.seeked[0].abs_diff(millis(5_700)) < millis(50),
            "{:?}",
            engine.seeked
        );
        engine.wait_for_playing(1, millis(4_500));
    }

    #[test]
    fn seek_past_the_audio_of_a_cut_flac_file_lands_and_goes_on_to_the_next_track() {
        let fixtures = Fixtures::new("located-cut");
        let whole = fixtures.flac("whole.flac", 8_000);
        // Its header still says 8 s.
        let bytes = std::fs::read(&whole).unwrap();
        let a = fixtures.dir.join("a.flac");
        std::fs::write(&a, &bytes[..bytes.len() / 2]).unwrap();
        let b = fixtures.flac("b.flac", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the cut track did not start", |engine| {
            engine.snapshot.position >= millis(300) && engine.snapshot.duration >= millis(7_000)
        });
        // The first step of the seek finds no audio after where it lands.
        engine.send(PlaybackCommand::Seek(millis(7_000)));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_serial == 1
        });
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Automatic);
        engine.wait_for_playing(1, millis(4_500));
    }

    #[test]
    fn commands_take_effect_while_the_frame_of_a_flac_seek_cannot_be_read() {
        let fixtures = Fixtures::new("located-held");
        let a = fixtures.flac("a.flac", 8_000);
        let b = fixtures.flac("b.flac", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(0);

        // The locator reads A as a network share that stopped answering
        // would, and the seek waits for it.
        let hold = crate::playback::file_source::test_support::hold(
            &a,
            crate::playback::file_source::test_support::Point::Locate,
        );
        engine.send(PlaybackCommand::Seek(millis(5_000)));
        engine.wait_until("the locator did not read", |_| hold.holds());
        engine.send(PlaybackCommand::SetVolume(0.5));
        engine.wait_until("the volume did not change", |engine| {
            (engine.snapshot.volume - 0.5).abs() < f32::EPSILON
        });
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("pause did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        // A newer seek waits behind it.
        engine.send(PlaybackCommand::Seek(millis(6_000)));
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        engine.send(PlaybackCommand::PlayAt(1));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(1);
        assert!(
            hold.holds(),
            "B played while the locator's read of A was held"
        );
        assert!(engine.seeked.is_empty(), "{:?}", engine.seeked);

        // Its answer, once the read returns, is for seeks that no longer
        // apply.
        hold.release();
        engine.send(PlaybackCommand::Seek(millis(2_000)));
        engine.wait_until("the seek in B did not land", |engine| {
            !engine.seeked.is_empty()
        });
        assert_eq!(engine.seeked.len(), 1, "{:?}", engine.seeked);
        assert!(
            engine.seeked[0].abs_diff(millis(2_000)) < millis(50),
            "{:?}",
            engine.seeked
        );
        assert_eq!(engine.snapshot.current.as_deref(), Some(b.as_path()));
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    /// `flac` with a PADDING block of `len` bytes after its STREAMINFO, as
    /// a save that adds metadata writes it: its frames lie `len` bytes
    /// later.
    fn with_padding(flac: &[u8], len: usize) -> Vec<u8> {
        // STREAMINFO, which is not the last metadata block.
        assert_eq!(&flac[..4], b"fLaC");
        assert_eq!(flac[4], 0);
        let mut padded = flac[..42].to_vec();
        padded.push(1);
        padded.extend_from_slice(&u32::try_from(len).unwrap().to_be_bytes()[1..]);
        padded.resize(padded.len() + len, 0);
        padded.extend_from_slice(&flac[42..]);
        padded
    }

    #[test]
    fn flac_seek_after_a_save_replaced_the_playing_file_starts_in_the_file_that_plays() {
        let fixtures = Fixtures::new("located-replaced");
        let a = fixtures.marked_flac("a.flac");
        let b = fixtures.flac("b.flac", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(0);

        // A save writes the file with 1 MiB more metadata beside it and
        // renames it over the one that plays, which the pipeline goes on
        // reading.
        let saved = fixtures.dir.join("a.flac.save");
        std::fs::write(&saved, with_padding(&std::fs::read(&a).unwrap(), 1 << 20)).unwrap();
        std::fs::rename(&saved, &a).unwrap();
        // The saved file's frames near the end lie past the end of the file
        // that plays.
        let target = millis(117_000);
        engine.send(PlaybackCommand::Seek(target));
        engine.wait_until("the seek did not land", |engine| !engine.seeked.is_empty());
        assert!(
            engine.seeked[0].abs_diff(target) < millis(50),
            "{:?}",
            engine.seeked
        );
        engine.wait_until("playback did not go on after the seek", |engine| {
            engine.snapshot.position_advancing && engine.snapshot.position >= millis(117_500)
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        assert_eq!(engine.changes.len(), 1, "{:?}", engine.changes);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    /// A FLAC seek that waits for the locator to read its frame holds the
    /// successor back until it lands, `case` in `window` (with the
    /// successor given to the pipeline) or before it, and with `repeat`.
    fn flac_seek_waiting_for_its_frame_holds_the_successor_back(
        case: &str,
        repeat: RepeatMode,
        window: bool,
    ) {
        let fixtures = Fixtures::new(&format!("located-held-handover-{case}"));
        let a = fixtures.flac("a.flac", 4_000);
        let b = fixtures.flac("b.flac", 4_500);
        let (successor, row) = if repeat == RepeatMode::One {
            (a.clone(), 0)
        } else {
            (b.clone(), 1)
        };
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(repeat));
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.send(PlaybackCommand::Play);
        if window {
            engine.wait_for_settled_window(&successor);
        } else {
            engine.wait_until_row_plays(0);
        }

        let hold = crate::playback::file_source::test_support::hold(
            &a,
            crate::playback::file_source::test_support::Point::Locate,
        );
        engine.send(PlaybackCommand::Seek(millis(500)));
        engine.wait_until(&format!("{case}: the locator did not read"), |_| {
            hold.holds()
        });
        if window {
            // The staged successor was withdrawn. The restarted run
            // prerolls in Paused and cannot play until the seek lands.
            assert_eq!(engine.playbin.current_state(), gst::State::Paused);
            assert_eq!(engine.playbin.pending_state(), gst::State::VoidPending);
            engine.wait_until("the staged successor was not withdrawn", |engine| {
                engine.cancelled_staging == 1
            });
        } else {
            // The original run plays to its end. The engine stops sampling
            // the position during a seek, so ask the pipeline directly.
            engine.wait_until("the first track did not reach its end", |engine| {
                engine
                    .playbin
                    .query_position::<gst::ClockTime>()
                    .is_some_and(|position| position >= gst::ClockTime::from_seconds(4))
            });
        }
        assert_eq!(engine.changes.len(), 1, "{case}: {:?}", engine.changes);
        assert!(engine.seeked.is_empty(), "{case}: {:?}", engine.seeked);

        hold.release();
        engine.wait_until(&format!("{case}: the seek did not land"), |engine| {
            !engine.seeked.is_empty()
        });
        let landed = Instant::now();
        assert!(
            engine.seeked[0].abs_diff(millis(500)) < millis(50),
            "{case}: {:?}",
            engine.seeked
        );
        assert_change(
            &engine.wait_for_changes(2),
            &successor,
            row,
            Expect::Gapless,
        );
        assert!(
            landed.elapsed() >= millis(3_000),
            "{case}: the successor started {:?} after the seek landed",
            landed.elapsed()
        );
    }

    #[test]
    fn a_flac_seek_waiting_for_its_frame_before_the_window_holds_the_successor_back() {
        flac_seek_waiting_for_its_frame_holds_the_successor_back("before", RepeatMode::Off, false);
    }

    #[test]
    fn a_flac_seek_waiting_for_its_frame_in_the_window_holds_the_successor_back() {
        flac_seek_waiting_for_its_frame_holds_the_successor_back("window", RepeatMode::Off, true);
    }

    #[test]
    fn a_flac_seek_waiting_for_its_frame_holds_a_repeat_one_replay_back() {
        flac_seek_waiting_for_its_frame_holds_the_successor_back(
            "repeat-one",
            RepeatMode::One,
            true,
        );
    }

    #[test]
    fn seek_before_the_pipeline_prerolls_lands_once_it_has() {
        let fixtures = Fixtures::new("seek-preroll");
        let a = fixtures.wav("a.wav", 6_000);
        let mut engine = DirectEngine::start();
        // The pipeline cannot preroll until the seek waits for it.
        let mut hold = OutputHold::new(&engine.runtime.playbin);
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![a]));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine
            .runtime
            .apply_command(PlaybackCommand::Seek(millis(3_000)));
        assert!(engine.runtime.queued_seek.is_some());
        assert!(engine.runtime.seek_in_flight.is_none());
        assert!(engine.runtime.playbin.current_state() < gst::State::Paused);
        hold.release();
        engine.wait_until("the seek did not land", |runtime| {
            runtime.snapshot.seek_landed_serial == 1
        });
        assert!(
            engine.runtime.snapshot.position.abs_diff(millis(3_000)) < millis(50),
            "{:?}",
            engine.runtime.snapshot
        );
        engine.wait_until("the position did not reach 3.2 s", |runtime| {
            runtime.snapshot.position >= millis(3_200)
        });
    }

    #[test]
    fn play_during_a_restart_waits_for_its_seek() {
        let fixtures = Fixtures::new("restart-play");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a, b], RepeatMode::Off);
        // Well after the pipeline was given B.
        engine.wait_until("the successor was not handed over by 3 s", |runtime| {
            runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline()
                && runtime.snapshot.position >= millis(3_000)
        });
        engine.runtime.apply_command(PlaybackCommand::Pause);
        engine
            .runtime
            .apply_command(PlaybackCommand::Seek(millis(500)));
        assert_eq!(engine.runtime.restart, Some(RunRestart::Prerolling));
        engine.runtime.apply_command(PlaybackCommand::Play);
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
        assert!(engine.runtime.playbin.current_state() <= gst::State::Paused);
        engine.wait_until("the seek did not land", |runtime| {
            runtime.snapshot.seek_landed_serial == 1
        });
        assert!(
            engine.runtime.snapshot.position.abs_diff(millis(500)) < millis(50),
            "{:?}",
            engine.runtime.snapshot
        );
        assert_eq!(engine.runtime.restart, None);
        engine.wait_until("the position did not reach 0.7 s", |runtime| {
            runtime.snapshot.position >= millis(700)
        });
        assert_eq!(engine.runtime.playbin.current_state(), gst::State::Playing);
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(0));
    }

    #[test]
    fn seek_that_takes_longer_than_playback_may_take_to_start_lands_and_plays() {
        let fixtures = Fixtures::new("slow-seek");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start();
        let mut hold = engine.hold_seek_of_a_restart(vec![a, b]);
        // However long the seek takes, the track has not failed to start.
        engine.runtime.playing_state_timeout = Duration::ZERO;
        for _ in 0..3 {
            engine.handle_posted_messages();
        }
        assert!(engine.errors().is_empty());
        assert!(engine.runtime.seek_in_flight.is_some());
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(0));
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);

        // Playback then has the usual time to start.
        engine.runtime.playing_state_timeout = GstPlaybackRuntime::PLAYING_STATE_TIMEOUT;
        hold.release();
        engine.wait_until("the seek did not land", |runtime| {
            runtime.snapshot.seek_landed_serial == 1
        });
        assert!(
            engine.runtime.snapshot.position.abs_diff(millis(500)) < millis(50),
            "{:?}",
            engine.runtime.snapshot
        );
        engine.wait_until("the position did not reach 0.7 s", |runtime| {
            runtime.snapshot.position >= millis(700)
        });
        assert_eq!(engine.runtime.playbin.current_state(), gst::State::Playing);
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(0));
        assert!(engine.errors().is_empty());
    }

    #[test]
    fn seek_that_fails_in_flight_is_reported_and_skipped() {
        let fixtures = Fixtures::new("failed-seek");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start();
        let mut hold = engine.hold_seek_of_a_restart(vec![a.clone(), b]);
        engine.runtime.playing_state_timeout = Duration::ZERO;
        engine.handle_posted_messages();
        assert!(engine.errors().is_empty());
        engine.runtime.playing_state_timeout = GstPlaybackRuntime::PLAYING_STATE_TIMEOUT;

        // The restarted run was given B once its seek had been applied.
        let source = engine.file_source(&a);
        engine.fail_reading(&source);
        let errors = engine.errors();
        assert_eq!(errors.len(), 1, "{errors:?}");
        assert_eq!(errors[0].path.as_deref(), Some(a.as_path()));
        assert_eq!(errors[0].detail, "injected read failure");
        assert_eq!(errors[0].outcome, PlaybackErrorOutcome::Skipped);
        assert!(!engine.runtime.seek_pending());
        assert_eq!(engine.runtime.restart, None);
        assert_eq!(engine.runtime.snapshot.seek_serial, 1);
        assert_eq!(engine.runtime.snapshot.seek_landed_serial, 0);

        hold.release();
        engine.wait_until("row 1 did not play 0.2 s", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.position >= millis(200)
        });
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
        assert!(engine.errors().is_empty());
    }

    #[test]
    fn bursts_merge_seeks_and_count_every_next_press() {
        let merged = merge_burst(vec![
            PlaybackCommand::Seek(millis(1_000)),
            PlaybackCommand::Poll,
            PlaybackCommand::Seek(millis(2_000)),
            PlaybackCommand::Seek(millis(3_000)),
            PlaybackCommand::Next,
            PlaybackCommand::Poll,
            PlaybackCommand::Next,
            PlaybackCommand::Previous,
            PlaybackCommand::Next,
            PlaybackCommand::Pause,
            PlaybackCommand::Next,
            PlaybackCommand::Seek(millis(4_000)),
        ]);
        let summary: Vec<String> = merged
            .iter()
            .map(|step| match step {
                EngineStep::Command(command) => format!("{command:?}"),
                EngineStep::Seek { position, requests } => {
                    format!("seek {} x{requests}", position.as_millis())
                }
                EngineStep::Navigate(moves) => format!("navigate {moves:?}"),
            })
            .collect();
        assert_eq!(
            summary,
            [
                "seek 3000 x3",
                "navigate [true, true, false, true]",
                "Pause",
                "navigate [true]",
                "seek 4000 x1",
                "Poll",
            ]
        );
    }

    #[test]
    fn next_presses_in_a_burst_start_only_the_track_they_end_on() {
        let fixtures = Fixtures::new("next-burst");
        let queue: Vec<_> = (0..5)
            .map(|index| fixtures.wav(&format!("{index}.wav"), 4_000 + 500 * index))
            .collect();
        let mut engine = DirectEngine::start();
        engine.play_until_opened(queue.clone(), RepeatMode::Off);
        let _ = engine.events.try_iter().count();
        engine
            .runtime
            .apply_step(EngineStep::Navigate(vec![true, true, true]));
        let changes: Vec<_> = engine
            .events
            .try_iter()
            .filter_map(|event| match event {
                PlaybackEvent::TrackChanged {
                    path,
                    queue_index,
                    kind,
                    ..
                } => Some((path, queue_index, kind)),
                _ => None,
            })
            .collect();
        assert_eq!(changes.len(), 1, "{changes:?}");
        assert_eq!((&changes[0].0, changes[0].1), (&queue[3], 3));
        assert!(matches!(changes[0].2, TrackChangeKind::Manual));
        engine.wait_until("the last track did not start", |runtime| {
            runtime.snapshot.duration.abs_diff(millis(5_500)) < millis(100)
        });

        // From the bridge, however the presses fall into bursts.
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(queue.clone()));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        for _ in 0..3 {
            engine.send(PlaybackCommand::Next);
        }
        engine.send(PlaybackCommand::Previous);
        engine.wait_for_playing(2, millis(5_000));
        let rows: Vec<_> = engine.changes.iter().map(|change| change.index).collect();
        assert_eq!(rows.first(), Some(&0));
        assert_eq!(rows.last(), Some(&2));
        assert!(rows.len() <= 5, "{rows:?}");
        assert!(engine
            .changes
            .iter()
            .all(|change| matches!(change.kind, TrackChangeKind::Manual)));
    }

    #[test]
    fn seek_in_a_short_track_keeps_its_successor_gapless() {
        // B is shorter than the pipeline reads ahead, so the pipeline was
        // given C before B became audible, and the seek restarts B. The new
        // run reads all of B while it prerolls, before its seek.
        let fixtures = Fixtures::new("short-seek");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 1_500);
        let c = fixtures.wav("c.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.send(PlaybackCommand::Seek(millis(300)));
        let sought = Instant::now();
        assert_change(&engine.wait_for_changes(3), &c, 2, Expect::Gapless);
        assert!(
            sought.elapsed() >= millis(1_000),
            "C became current {:?} after the seek",
            sought.elapsed()
        );
        assert_eq!(engine.seeked.len(), 1);
        assert!(
            engine.seeked[0].abs_diff(millis(300)) < millis(50),
            "{:?}",
            engine.seeked
        );
        engine.wait_for_playing(2, millis(4_500));
    }

    #[test]
    fn repeat_one_replays_gaplessly_after_seeks() {
        repeat_one_replays_gaplessly_after_seeks_of(false);
    }

    #[test]
    fn repeat_one_replays_a_flac_track_gaplessly_after_seeks() {
        repeat_one_replays_gaplessly_after_seeks_of(true);
    }

    fn repeat_one_replays_gaplessly_after_seeks_of(flac: bool) {
        let fixtures = Fixtures::new(if flac {
            "located-repeat"
        } else {
            "repeat-seek"
        });
        let a = fixtures.wav_or_flac(flac, "a", 4_000);
        let b = fixtures.wav_or_flac(flac, "b", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.3 s", |engine| {
            engine.snapshot.position >= millis(300)
        });
        // Before the pipeline asked for the replay, then inside its window.
        engine.send(PlaybackCommand::Seek(millis(2_500)));
        let replay = engine.wait_for_changes(2);
        assert_change(&replay, &a, 0, Expect::Gapless);
        engine.prepared.clear();
        engine.wait_for_settled_window(&a);
        engine.send(PlaybackCommand::Seek(millis(2_000)));
        let sought = Instant::now();
        let second = engine.wait_for_changes(3);
        assert_change(&second, &a, 0, Expect::Gapless);
        assert!(
            sought.elapsed() >= millis(1_500),
            "{:?} {:?} {:?}",
            sought.elapsed(),
            engine.changes,
            engine.seeked
        );
        assert_ne!(second.token, replay.token);
        assert_eq!(engine.seeked.len(), 2, "{:?}", engine.seeked);
    }

    #[test]
    fn enabling_repeat_one_inside_the_window_replays_the_audible_track() {
        let fixtures = Fixtures::new("repeat-toggle");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_settled_window(&b);
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        assert_change(&engine.wait_for_changes(2), &a, 0, Expect::Gapless);
        engine.wait_for_playing(0, millis(4_000));
    }

    #[test]
    fn repeat_one_reports_each_replay_as_a_track_change() {
        let fixtures = Fixtures::new("repeat-one");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_window(&a);
        let replay = engine.wait_for_changes(2);
        assert_change(&replay, &a, 0, Expect::Gapless);
        assert_ne!(replay.token, engine.changes[0].token);
        engine.wait_until("the replay did not become current", |engine| {
            engine.snapshot.track_token == replay.token
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        assert!(engine.snapshot.position < millis(1_000));
        assert_eq!(engine.changes.len(), 2, "one track change per play");
    }

    /// How far ahead of `CLOCK_MONOTONIC` the test clock reads, so that a
    /// time stamp tells which clock it came from.
    const CLOCK_SHIFT: Duration = Duration::from_secs(1_000_000);

    /// `CLOCK_MONOTONIC` shifted by [`CLOCK_SHIFT`]. It runs at the rate of
    /// the pipeline clock, so samples stamped with it can be extrapolated.
    fn shifted_clock() -> MonotonicClock {
        Arc::new(|| clock::monotonic_now().saturating_add(CLOCK_SHIFT))
    }

    /// How much later than it was read a position may be stamped, or how
    /// much later a sink may report it, when the scheduler delays the
    /// engine or the pipeline under load.
    const SAMPLE_SLACK: Duration = Duration::from_millis(150);
    /// How far a position may fall behind real time between two samples
    /// that both advance: a starved sink holds its position until it has
    /// rendered the next buffer.
    const STALL_SLACK: Duration = Duration::from_millis(300);

    fn signed_millis(value: Duration) -> i128 {
        i128::try_from(value.as_micros()).unwrap() / 1_000
    }

    /// Check that consecutive snapshots describe one playback clock that
    /// the UI can extrapolate: time stamps come from `clock` and do not go
    /// back; within a track and seek, the position neither runs ahead of
    /// real time nor goes back, and keeps up with it while it advances;
    /// a gapless switch goes on where the previous track ended.
    #[track_caller]
    fn assert_continuous(snapshots: &[PlaybackSnapshot], now: MonotonicTime) {
        let shifted_epoch = MonotonicTime::default().saturating_add(CLOCK_SHIFT);
        let violations: Vec<String> = snapshots
            .windows(2)
            .filter_map(|pair| {
                let (previous, next) = (&pair[0], &pair[1]);
                let elapsed = next
                    .position_sampled_at
                    .saturating_duration_since(previous.position_sampled_at);
                let position = signed_millis(next.position);
                let start = signed_millis(previous.position);
                let elapsed_ms = signed_millis(elapsed);
                let slack = signed_millis(SAMPLE_SLACK);
                let went_back = previous
                    .position_sampled_at
                    .saturating_duration_since(next.position_sampled_at);
                let problem = if went_back > SAMPLE_SLACK {
                    // Only a predicted start of a gapless successor may be
                    // later than the sample after it.
                    Some("time stamp went back".to_string())
                } else if next.position_advancing
                    && !(shifted_epoch..=now).contains(&next.position_sampled_at)
                {
                    Some("time stamp is not from the injected clock".to_string())
                } else if next.track_token != previous.track_token {
                    // A gapless switch: the new track starts where the
                    // previous one ended.
                    let gapless = previous.position_advancing
                        && next.position_advancing
                        && !previous.duration.is_zero();
                    let expected = start + elapsed_ms - signed_millis(previous.duration);
                    (gapless && (position - expected).abs() > slack).then(|| {
                        format!("a gapless switch landed at {position} ms, not {expected} ms")
                    })
                } else if next.seek_landed_serial != previous.seek_landed_serial {
                    // A seek landed; its target is checked by the test.
                    None
                } else if position > start + elapsed_ms + slack {
                    Some(format!("ran ahead of real time ({elapsed_ms} ms)"))
                } else if position + slack < start {
                    Some("went back".to_string())
                } else if previous.position_advancing
                    && next.position_advancing
                    && position + signed_millis(STALL_SLACK) < start + elapsed_ms
                {
                    Some(format!("fell behind real time ({elapsed_ms} ms)"))
                } else {
                    None
                };
                problem.map(|problem| {
                    format!(
                        "{problem}: {:?} at {} -> {:?} at {} (token {} -> {}, advancing {} -> {})",
                        previous.position,
                        previous.position_sampled_at.as_nanos(),
                        next.position,
                        next.position_sampled_at.as_nanos(),
                        previous.track_token,
                        next.track_token,
                        previous.position_advancing,
                        next.position_advancing,
                    )
                })
            })
            .collect();
        assert!(
            violations.is_empty(),
            "{violations:#?}\nsnapshots (position, time stamp, advancing, token):\n{}",
            snapshots
                .iter()
                .map(|snapshot| format!(
                    "  {:?} {} {} {}",
                    snapshot.position,
                    snapshot.position_sampled_at.as_nanos(),
                    snapshot.position_advancing,
                    snapshot.track_token
                ))
                .collect::<Vec<_>>()
                .join("\n")
        );
    }

    #[test]
    fn position_samples_are_the_raw_pipeline_position_at_their_time_stamp() {
        let fixtures = Fixtures::new("raw-position");
        let a = fixtures.wav("a.wav", 6_000);
        let clock = shifted_clock();
        let mut engine = DirectEngine::start_with_clock(Arc::clone(&clock));
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.wait_until("the position did not advance from 0.3 s", |runtime| {
            runtime.snapshot.position_advancing && runtime.snapshot.position >= millis(300)
        });
        for _ in 0..10 {
            let before = clock();
            engine.runtime.poll();
            let after = clock();
            let queried = engine
                .runtime
                .playbin
                .query_position::<gst::ClockTime>()
                .map(|position| Duration::from_nanos(position.nseconds()))
                .unwrap();
            let queried_at = clock();
            let snapshot = &engine.runtime.snapshot;
            assert!(snapshot.position_advancing, "{snapshot:?}");
            assert!(
                (before..=after).contains(&snapshot.position_sampled_at),
                "{snapshot:?} was not stamped while it was polled"
            );
            // The pipeline advanced from the sample in real time, which an
            // estimate that smooths or extrapolates the position would not
            // match.
            let advanced = queried.checked_sub(snapshot.position);
            let window = queried_at.saturating_duration_since(before);
            assert!(
                advanced.is_some_and(|advanced| advanced <= window + millis(2)),
                "the pipeline was at {queried:?} {window:?} after a sample of {:?}",
                snapshot.position
            );
        }
        let events: Vec<_> = engine.events.try_iter().collect();
        assert!(events
            .iter()
            .any(|event| matches!(event, PlaybackEvent::Snapshot(_))));
    }

    #[test]
    fn position_stays_continuous_across_a_seek_a_pause_and_a_gapless_switch() {
        let fixtures = Fixtures::new("continuous");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let clock = shifted_clock();
        let mut engine = Engine::start_with_clock(Arc::clone(&clock));
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not advance from 0.3 s", |engine| {
            engine.snapshot.position_advancing && engine.snapshot.position >= millis(300)
        });

        engine.send(PlaybackCommand::Seek(millis(1_500)));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 1
        });
        let landed = engine
            .snapshots
            .iter()
            .find(|snapshot| snapshot.seek_landed_serial == 1)
            .unwrap()
            .clone();
        assert!(
            landed.position.abs_diff(millis(1_500)) < millis(50),
            "{landed:?}"
        );
        engine.wait_until("playback did not go on from the seek", |engine| {
            engine.snapshot.position_advancing && engine.snapshot.position >= millis(1_800)
        });

        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        let paused = engine.snapshot.clone();
        assert!(!paused.position_advancing);
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not resume", |engine| {
            engine.snapshot.position_advancing
        });
        let resumed = engine.snapshot.clone();
        // Playback resumes where it paused, however long it was paused.
        assert!(
            resumed.position >= paused.position
                && resumed.position
                    <= paused.position
                        + resumed
                            .position_sampled_at
                            .saturating_duration_since(clock())
                        + SAMPLE_SLACK,
            "paused at {paused:?}, resumed at {resumed:?}"
        );

        let change = engine.wait_for_changes(2);
        assert_change(&change, &b, 1, Expect::Gapless);
        engine.wait_until("the successor did not play 0.3 s", |engine| {
            engine.snapshot.track_token == change.token
                && engine.snapshot.position_advancing
                && engine.snapshot.position >= millis(300)
        });
        assert_continuous(&engine.snapshots, clock());
    }

    #[test]
    fn position_stays_continuous_across_a_repeat_one_replay() {
        let fixtures = Fixtures::new("continuous-repeat");
        let a = fixtures.wav("a.wav", 4_000);
        let clock = shifted_clock();
        let mut engine = Engine::start_with_clock(Arc::clone(&clock));
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Play);
        let replay = engine.wait_for_changes(2);
        assert_change(&replay, &a, 0, Expect::Gapless);
        engine.wait_until("the replay did not play 0.3 s", |engine| {
            engine.snapshot.track_token == replay.token
                && engine.snapshot.position_advancing
                && engine.snapshot.position >= millis(300)
        });
        assert_continuous(&engine.snapshots, clock());
    }

    /// Holds the segment of the second stream that starts at the output,
    /// which follows that stream's `stream-start`, until released.
    /// Meanwhile the output still applies the previous stream's segment,
    /// as when the scheduler holds back the streaming thread between the
    /// two events, and a position query answers from it.
    struct SegmentHold {
        pad: gst::Pad,
        probe: Option<gst::PadProbeId>,
        state: Arc<(Mutex<SegmentHoldState>, Condvar)>,
    }

    #[derive(Default)]
    struct SegmentHoldState {
        /// Groups of the streams that started at the output.
        groups: Vec<Option<gst::GroupId>>,
        /// Whether the segment of the second stream was reached.
        held: bool,
        released: bool,
    }

    impl SegmentHold {
        fn new(playbin: &gst::Element) -> Self {
            let pad = output_sink_pad(playbin);
            let state = Arc::new((Mutex::new(SegmentHoldState::default()), Condvar::new()));
            let hold = Arc::clone(&state);
            let probe = pad.add_probe(gst::PadProbeType::EVENT_DOWNSTREAM, move |_, info| {
                let Some(gst::PadProbeData::Event(event)) = &info.data else {
                    return gst::PadProbeReturn::Ok;
                };
                let (lock, changed) = &*hold;
                let mut state = lock.lock().unwrap();
                match event.view() {
                    gst::EventView::StreamStart(start) => {
                        if state.groups.last() != Some(&start.group_id()) {
                            state.groups.push(start.group_id());
                        }
                    }
                    gst::EventView::Segment(_) if state.groups.len() == 2 && !state.held => {
                        state.held = true;
                        changed.notify_all();
                        let _ = changed.wait_timeout_while(state, TIMEOUT, |state| !state.released);
                    }
                    _ => {}
                }
                gst::PadProbeReturn::Ok
            });
            assert!(probe.is_some());
            Self { pad, probe, state }
        }

        fn held(&self) -> bool {
            self.state.0.lock().unwrap().held
        }

        /// Group of the second stream that started at the output.
        fn held_group(&self) -> Option<gst::GroupId> {
            self.state
                .0
                .lock()
                .unwrap()
                .groups
                .get(1)
                .copied()
                .flatten()
        }

        fn release(&mut self) {
            let (lock, changed) = &*self.state;
            lock.lock().unwrap().released = true;
            changed.notify_all();
            if let Some(probe) = self.probe.take() {
                self.pad.remove_probe(probe);
            }
        }
    }

    impl Drop for SegmentHold {
        fn drop(&mut self) {
            self.release();
        }
    }

    /// How long after the successor's start the output is held on the
    /// previous stream's segment: longer than the pipeline takes to play
    /// past the end of that stream, after which its position stops there.
    const SEGMENT_HOLD: Duration = Duration::from_millis(1_500);

    /// Play `queue` in `mode` and hold the gapless successor's segment at
    /// the output, so the engine commits the successor and polls while
    /// the output still answers position queries from the previous
    /// stream. The successor must stay at its start until the output
    /// applies its segment, and then go on from there.
    fn assert_successor_waits_for_its_segment(queue: Vec<PathBuf>, mode: RepeatMode) {
        let clock = shifted_clock();
        let mut engine = DirectEngine::start_with_clock(Arc::clone(&clock));
        let mut hold = SegmentHold::new(&engine.runtime.playbin);
        engine.play_until_opened(queue, mode);
        let previous_token = engine.runtime.snapshot.track_token;
        engine.wait_until("the successor's segment was not held", |_| hold.held());
        engine.wait_until("the successor was not committed", |runtime| {
            runtime.snapshot.track_token != previous_token
        });
        assert!(hold.held_group().is_some(), "the successor has a group");
        let switched = engine.runtime.snapshot.clone();
        assert!(switched.position_advancing, "{switched:?}");
        assert_eq!(switched.position, Duration::ZERO, "{switched:?}");

        // The output answers from the previous stream, near its end.
        let until = switched.position_sampled_at.saturating_add(SEGMENT_HOLD);
        let mut snapshots = Vec::new();
        engine.wait_until("the hold did not last", |runtime| {
            snapshots.push(runtime.snapshot.clone());
            clock() >= until
        });
        let stale = engine
            .runtime
            .playbin
            .query_position::<gst::ClockTime>()
            .map(|position| Duration::from_nanos(position.nseconds()));
        assert!(
            stale.is_some_and(|stale| stale >= millis(3_000)),
            "the output answered {stale:?}, not from the previous stream"
        );
        let moved: Vec<_> = snapshots
            .iter()
            .filter(|snapshot| {
                snapshot.track_token != switched.track_token
                    || snapshot.position != Duration::ZERO
                    || snapshot.position_sampled_at != switched.position_sampled_at
                    || !snapshot.position_advancing
            })
            .collect();
        assert!(
            moved.is_empty(),
            "the successor left its start at {switched:?} before its segment applied: {moved:#?}"
        );
        // A seek or a restart of the run starts from where the successor's
        // sample has reached, not from the previous stream's position.
        let since_start = clock().saturating_duration_since(switched.position_sampled_at);
        let position = engine.runtime.current_track_position();
        assert!(
            position.abs_diff(since_start) < SAMPLE_SLACK,
            "the successor is at {position:?}, {since_start:?} after its start"
        );

        // Once its segment applies, the successor goes on from its start.
        hold.release();
        engine.wait_until("the successor did not advance", |runtime| {
            runtime.snapshot.position > Duration::ZERO
        });
        let resumed = &engine.runtime.snapshot;
        assert_eq!(resumed.track_token, switched.track_token);
        let since_start = resumed
            .position_sampled_at
            .saturating_duration_since(switched.position_sampled_at);
        assert!(
            resumed.position <= since_start + SAMPLE_SLACK,
            "{resumed:?} is {since_start:?} after the successor's start"
        );
    }

    #[test]
    fn gapless_successor_stays_at_its_start_until_its_segment_applies() {
        let fixtures = Fixtures::new("held-segment");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        assert_successor_waits_for_its_segment(vec![a, b], RepeatMode::Off);
    }

    #[test]
    fn repeat_one_replay_stays_at_its_start_until_its_segment_applies() {
        // #187: the replay's first samples read the previous pass.
        let fixtures = Fixtures::new("held-segment-repeat");
        let a = fixtures.wav("a.wav", 4_000);
        assert_successor_waits_for_its_segment(vec![a], RepeatMode::One);
    }

    /// Play `queue` in `mode` and let the output apply the gapless
    /// successor's segment before the engine sees the successor start on
    /// the bus. The previous track must keep its position meanwhile, rather
    /// than show the successor's start, and the successor must go on from
    /// where it ends.
    fn assert_previous_track_waits_for_the_successors_start(queue: Vec<PathBuf>, mode: RepeatMode) {
        let clock = shifted_clock();
        let mut engine = DirectEngine::start_with_clock(Arc::clone(&clock));
        engine.play_until_opened(queue, mode);
        let previous_group = engine.runtime.last_stream_group;
        assert!(previous_group.is_some());
        let stream_start = engine.handle_messages_until("the successor's start", |message| {
            matches!(message.view(), gst::MessageView::StreamStart(start)
                if start.group_id() != previous_group)
        });
        let gst::MessageView::StreamStart(start) = stream_start.view() else {
            unreachable!();
        };
        let successor_group = start.group_id();
        let output = Arc::clone(&engine.runtime.output_segments);
        let previous = engine.runtime.snapshot.clone();
        let mut polled = Vec::new();
        let deadline = Instant::now() + TIMEOUT;
        while output.applied() != OutputSegment::Of(successor_group) {
            assert!(
                Instant::now() < deadline,
                "{}",
                engine.report("the output did not apply the successor's segment")
            );
            engine.runtime.poll();
            polled.push(engine.runtime.snapshot.clone());
            std::thread::sleep(millis(1));
        }
        for _ in 0..5 {
            engine.runtime.poll();
            polled.push(engine.runtime.snapshot.clone());
        }
        polled.insert(0, previous.clone());
        let moved: Vec<_> = polled
            .windows(2)
            .filter(|pair| {
                pair[1].track_token != previous.track_token || pair[1].position < pair[0].position
            })
            .collect();
        assert!(
            moved.is_empty(),
            "the previous track went back before the successor started: {moved:#?}"
        );
        let reached = polled.last().unwrap().position;
        let position = engine.runtime.current_track_position();
        assert!(
            position >= reached,
            "a seek would start the previous track at {position:?}, not past {reached:?}"
        );

        engine.runtime.handle_bus_message(&stream_start);
        assert_ne!(engine.runtime.snapshot.track_token, previous.track_token);
        let successor = engine.runtime.snapshot.track_token;
        engine.wait_until("the successor did not play 0.3 s", |runtime| {
            runtime.snapshot.track_token == successor
                && runtime.snapshot.position_advancing
                && runtime.snapshot.position >= millis(300)
        });
        let snapshots: Vec<_> = engine
            .events
            .try_iter()
            .filter_map(|event| match event {
                PlaybackEvent::Snapshot(snapshot) => Some(snapshot),
                _ => None,
            })
            .collect();
        assert_continuous(&snapshots, clock());
    }

    #[test]
    fn previous_track_keeps_its_position_until_the_gapless_successor_starts() {
        let fixtures = Fixtures::new("early-segment");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        assert_previous_track_waits_for_the_successors_start(vec![a, b], RepeatMode::Off);
    }

    #[test]
    fn previous_pass_keeps_its_position_until_the_repeat_one_replay_starts() {
        let fixtures = Fixtures::new("early-segment-repeat");
        let a = fixtures.wav("a.wav", 4_000);
        assert_previous_track_waits_for_the_successors_start(vec![a], RepeatMode::One);
    }

    #[test]
    fn stopped_track_plays_again_under_its_token_after_a_stopped_snapshot() {
        // The bridge counts a new play of a stopped track by the stopped
        // snapshot before it, since the engine reports no track change and
        // the track keeps its token.
        let fixtures = Fixtures::new("stop-replay");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Play);
        let first = engine.wait_for_changes(1);
        engine.wait_until("the track did not play 1 s", |engine| {
            engine.snapshot.position >= Duration::from_secs(1)
        });
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("the track did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        let stopped_at = engine.snapshots.len() - 1;
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the stopped track did not play again", |engine| {
            engine.snapshot.state == PlaybackState::Playing && engine.snapshot.position_advancing
        });
        assert_eq!(engine.changes.len(), 1, "{:?}", engine.changes);
        let replay = &engine.snapshots[stopped_at..];
        assert_eq!(replay[0].state, PlaybackState::Stopped);
        assert!(
            replay
                .iter()
                .all(|snapshot| snapshot.track_token == first.token
                    && snapshot.current.as_ref() == Some(&a)),
            "{replay:?}"
        );
        assert!(engine.snapshot.position < Duration::from_secs(1));
    }

    #[test]
    fn same_file_queued_twice_advances_to_the_second_row() {
        let fixtures = Fixtures::new("duplicate");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), a.clone()]));
        engine.send(PlaybackCommand::Play);
        let second = engine.wait_for_changes(2);
        assert_change(&second, &a, 1, Expect::Gapless);
        engine.wait_until("row 1 did not become current", |engine| {
            engine.snapshot.current_queue_index == Some(1)
        });
        assert_eq!(engine.snapshot.track_token, second.token);
        assert_eq!(engine.changes.len(), 2, "one track change per play");
    }

    fn assert_mp3_playback() {
        gst::init().unwrap();
        assert!(
            gst::ElementFactory::find("mpegaudioparse").is_some()
                && ["mpg123audiodec", "avdec_mp3", "avdec_mp3float"]
                    .iter()
                    .any(|name| gst::ElementFactory::find(name).is_some()),
            "install an MP3 parser and decoder (GStreamer good and libav plugins)"
        );
    }

    #[test]
    fn duration_refinements_apply_after_a_gapless_switch() {
        assert_mp3_playback();
        let fixtures = Fixtures::new("vbr");
        let track = fixtures.vbr_mp3("vbr.mp3");
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            track.clone(),
            track.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &track, 1, Expect::Gapless);

        // The parser first estimates the duration from the low bitrate at
        // the start and refines it while reading on. The refined value must
        // replace the first one, and the successor's own first estimate
        // must not replace it before the switch.
        let first_token = engine.changes[0].token;
        let first_row: Vec<_> = engine
            .snapshots
            .iter()
            .filter(|snapshot| snapshot.track_token == first_token)
            .map(|snapshot| snapshot.duration)
            .filter(|duration| !duration.is_zero())
            .collect();
        let (Some(&estimate), Some(&refined)) = (first_row.first(), first_row.last()) else {
            panic!("no duration for the first row");
        };
        assert!(estimate > refined + Duration::from_secs(1), "{first_row:?}");
        let refined_at = first_row
            .iter()
            .position(|duration| *duration == refined)
            .unwrap();
        assert!(
            first_row[refined_at..]
                .iter()
                .all(|duration| *duration == refined),
            "{first_row:?}"
        );
        assert!(
            refined.abs_diff(vbr_duration()) < vbr_duration() / 5,
            "{refined:?} for {:?}",
            vbr_duration()
        );
        engine.wait_for_playing(1, refined);
    }

    #[test]
    fn corrupt_or_missing_current_track_is_reported_and_skipped() {
        // A missing track fails the pipeline's start at once.
        for missing in [false, true] {
            let fixtures = Fixtures::new(if missing {
                "missing-current"
            } else {
                "corrupt-current"
            });
            let bad = if missing {
                fixtures.dir.join("missing.wav")
            } else {
                fixtures.corrupt("bad.wav")
            };
            let b = fixtures.wav("b.wav", 4_500);
            let mut engine = Engine::start();
            engine.send(PlaybackCommand::LoadQueue(vec![bad.clone(), b.clone()]));
            engine.send(PlaybackCommand::Play);
            let error = engine.wait_for_errors(1);
            assert_eq!(error.path.as_deref(), Some(bad.as_path()));
            assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
            assert!(!error.detail.is_empty(), "missing: {missing}");
            assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Automatic);
            engine.wait_for_playing(1, millis(4_500));
            assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        }
    }

    #[test]
    fn corrupt_track_in_the_middle_is_skipped_after_the_track_before_it() {
        // The corrupt track is handed to the pipeline as the successor of
        // A and fails to open while A plays.
        let fixtures = Fixtures::new("corrupt-successor");
        let a = fixtures.wav("a.wav", 4_000);
        let bad = fixtures.corrupt("bad.wav");
        let c = fixtures.wav("c.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, bad.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        let started = Instant::now();
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(bad.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);

        let change = engine.wait_for_changes(2);
        assert_change(&change, &c, 2, Expect::Automatic);
        assert!(
            started.elapsed() >= millis(3_500),
            "A was cut short: C started {:?} after A",
            started.elapsed()
        );
        engine.wait_for_playing(2, millis(4_500));
        assert_eq!(engine.errors.len(), 1);
        assert!(engine
            .snapshots
            .iter()
            .all(|snapshot| snapshot.current_queue_index != Some(1)));
    }

    #[test]
    fn successor_renamed_before_its_remap_is_reported_and_skipped() {
        // The rename reaches the engine only after the pipeline failed to
        // open the old path.
        let fixtures = Fixtures::new("rename-before-remap");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let renamed = fixtures.dir.join("renamed b.wav");
        std::fs::rename(&b, &renamed).unwrap();
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        let started = Instant::now();
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(b.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
        assert_change(&engine.wait_for_changes(2), &c, 2, Expect::Automatic);
        assert!(
            started.elapsed() >= millis(3_500),
            "A was cut short: C started {:?} after A",
            started.elapsed()
        );

        // Once the rename arrives, the track plays from its new path.
        engine.send(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
            (b, renamed.clone()),
        ]))));
        engine.send(PlaybackCommand::PlayAt(1));
        assert_change(&engine.wait_for_changes(3), &renamed, 1, Expect::Manual);
        engine.wait_for_playing(1, millis(4_500));
        assert_eq!(engine.errors.len(), 1);
    }

    /// The runtime without its thread, so a test decides when it handles
    /// each bus message.
    struct DirectEngine {
        runtime: GstPlaybackRuntime,
        bus: gst::Bus,
        events: Receiver<PlaybackEvent>,
        _analysis: Receiver<AnalysisCommand>,
        trace: Trace,
    }

    impl DirectEngine {
        fn start() -> Self {
            Self::start_with_clock(clock::system_clock())
        }

        /// Start a runtime that stamps its position samples with `clock`.
        fn start_with_clock(clock: MonotonicClock) -> Self {
            Self::start_on(fake_output, clock)
        }

        /// Start a runtime that plays to the output `build_output` makes.
        fn start_with_output(build_output: fn() -> anyhow::Result<gst::Element>) -> Self {
            Self::start_on(build_output, clock::system_clock())
        }

        fn start_on(
            build_output: fn() -> anyhow::Result<gst::Element>,
            clock: MonotonicClock,
        ) -> Self {
            gst::init().unwrap();
            let (analysis_tx, analysis) = unbounded();
            let (event_tx, events) = unbounded();
            let (mut runtime, bus) =
                start_gst_engine(event_tx, analysis_tx, || Ok((build_output()?, None)))
                    .expect("engine starts");
            runtime.clock = clock;
            let trace = Trace::new(&runtime);
            Self {
                runtime,
                bus,
                events,
                _analysis: analysis,
                trace,
            }
        }

        /// Describe what the runtime and its pipeline do, for a wait for
        /// `what` that timed out.
        fn report(&self, what: &str) -> String {
            let runtime = &self.runtime;
            let snapshot = &runtime.snapshot;
            let engine = format!(
                "  snapshot: {:?}, row {:?}, position {:?} of {:?}, current {:?}\n  \
                 restart {:?}, queued seek {:?}, seek in flight {:?}, Playing requested \
                 {:?} ago, awaiting the run's stream start: {}\n",
                snapshot.state,
                snapshot.current_queue_index,
                snapshot.position,
                snapshot.duration,
                snapshot.current,
                runtime.restart,
                runtime.queued_seek,
                runtime.seek_in_flight,
                runtime.playing_state_requested_at.map(|at| at.elapsed()),
                runtime.awaiting_run_stream_start,
            );
            self.trace.report(what, &engine)
        }

        /// Handle bus messages until one matches `stop`, which is returned
        /// unhandled. Panics with a report of `what` was awaited on
        /// timeout.
        #[track_caller]
        fn handle_messages_until(
            &mut self,
            what: &str,
            mut stop: impl FnMut(&gst::Message) -> bool,
        ) -> gst::Message {
            let deadline = Instant::now() + TIMEOUT;
            while Instant::now() < deadline {
                let Some(message) = self.bus.timed_pop(gst::ClockTime::from_mseconds(20)) else {
                    continue;
                };
                if stop(&message) {
                    return message;
                }
                self.runtime.handle_bus_message(&message);
            }
            panic!("{}", self.report(&format!("no {what} on the bus")));
        }

        /// Handle bus messages and poll until `done` holds, or panic with a
        /// report of `what` was awaited.
        #[track_caller]
        fn wait_until(&mut self, what: &str, mut done: impl FnMut(&GstPlaybackRuntime) -> bool) {
            let deadline = Instant::now() + TIMEOUT;
            while !done(&self.runtime) {
                assert!(Instant::now() < deadline, "{}", self.report(what));
                if let Some(message) = self.bus.timed_pop(gst::ClockTime::from_mseconds(20)) {
                    self.runtime.handle_bus_message(&message);
                }
                while let Ok(located) = self.runtime.located_rx.try_recv() {
                    self.runtime.handle_located(located);
                }
                self.runtime.handle_stream_volume_reports();
                self.runtime.poll();
            }
        }

        /// Play `queue` until the pipeline has opened the first track, and
        /// return the file source that reads it.
        fn play_until_opened(&mut self, queue: Vec<PathBuf>, mode: RepeatMode) -> gst::Element {
            let first = queue[0].clone();
            self.runtime
                .apply_command(PlaybackCommand::SetRepeatMode(mode));
            self.runtime
                .apply_command(PlaybackCommand::LoadQueue(queue));
            self.runtime.apply_command(PlaybackCommand::Play);
            let stream_start = self.handle_messages_until("stream start", |message| {
                matches!(message.view(), gst::MessageView::StreamStart(_))
            });
            self.runtime.handle_bus_message(&stream_start);
            self.file_source(&first)
        }

        /// The source that reads `file`. The pipeline can have been handed
        /// the successor already, whose source reads another file.
        fn file_source(&self, file: &Path) -> gst::Element {
            self.runtime
                .playbin
                .clone()
                .downcast::<gst::Bin>()
                .unwrap()
                .iterate_recurse()
                .into_iter()
                .filter_map(Result::ok)
                .find(|element| {
                    element.factory().is_some_and(|factory| {
                        factory.name() == crate::playback::file_source::FACTORY_NAME
                    }) && input_file(Some(element.upcast_ref())).as_deref() == Some(file)
                })
                .expect("file source")
        }

        /// Play `queue`, of two tracks, and seek to 0.5 s after the pipeline
        /// was given the second, so that the first restarts. Returns once
        /// the restarted run was given the seek, which `OutputHold` keeps
        /// from landing.
        fn hold_seek_of_a_restart(&mut self, queue: Vec<PathBuf>) -> OutputHold {
            self.play_until_opened(queue, RepeatMode::Off);
            self.wait_until("the successor was not handed over by 3 s", |runtime| {
                runtime
                    .queue_state
                    .lock()
                    .unwrap()
                    .successor_handed_to_pipeline()
                    && runtime.snapshot.position >= millis(3_000)
            });
            // The engine loop would have finished the fade-in by now.
            self.finish_fade();
            self.runtime
                .apply_command(PlaybackCommand::Seek(millis(500)));
            assert_eq!(self.runtime.restart, Some(RunRestart::Prerolling));
            let playbin = self.runtime.playbin.clone();
            let prerolled = self.handle_messages_until("async-done of the restart", |message| {
                matches!(message.view(), gst::MessageView::AsyncDone(_))
                    && message.src().is_some_and(|src| src == &playbin)
            });
            let hold = OutputHold::new(&playbin);
            self.runtime.handle_bus_message(&prerolled);
            assert_eq!(self.runtime.restart, Some(RunRestart::Seeking));
            assert!(self.runtime.seek_in_flight.is_some());
            hold
        }

        /// Handle the bus messages posted so far, and poll.
        fn handle_posted_messages(&mut self) {
            while let Some(message) = self.bus.pop() {
                self.runtime.handle_bus_message(&message);
            }
            self.runtime.poll();
        }

        /// Fail reading from `source`, as a disk error would, and handle
        /// the error.
        fn fail_reading(&mut self, source: &gst::Element) {
            let error =
                gst::message::Error::builder(gst::ResourceError::Read, "injected read failure")
                    .src(source)
                    .build();
            self.bus.post(error).unwrap();
            let error = self.handle_messages_until("posted error", |message| {
                matches!(message.view(), gst::MessageView::Error(_))
            });
            self.runtime.handle_bus_message(&error);
        }

        fn errors(&self) -> Vec<PlaybackError> {
            self.events
                .try_iter()
                .filter_map(|event| match event {
                    PlaybackEvent::Error(error) => Some(error),
                    _ => None,
                })
                .collect()
        }
    }

    #[test]
    fn a_sink_error_allows_reselecting_a_still_connected_device() {
        let mut engine = DirectEngine::start();
        let sink = gst::ElementFactory::make("pulsesink").build().unwrap();
        engine.runtime.output_sink = Some(sink.clone());
        let device = AudioDevice::new("usb.1".into(), "DAC".into()).unwrap();
        let output = AudioOutput {
            device: Some(device.clone()),
            ..Default::default()
        };
        engine
            .runtime
            .route_output(output.clone(), Arc::from([device]));
        let error = gst::message::Error::builder(gst::ResourceError::OpenWrite, "failed to open")
            .src(&sink)
            .build();
        engine.runtime.handle_bus_message(&error);
        assert!(sink.property::<Option<String>>("device").is_none());
        assert!(
            matches!(engine.events.try_iter().last(), Some(PlaybackEvent::AudioDevices(list)) if list.is_empty())
        );
        engine
            .runtime
            .apply_command(PlaybackCommand::SetAudioOutput(output));
        assert_eq!(sink.property::<String>("device"), "usb.1");
        assert!(
            matches!(engine.events.try_iter().last(), Some(PlaybackEvent::AudioDevices(list)) if list.len() == 1)
        );
    }

    #[test]
    fn audio_output_follows_the_saved_device_without_resuming_or_changing_tracks() {
        let fixtures = Fixtures::new("audio-output");
        let a = fixtures.wav("a.wav", 1500);
        let b = fixtures.wav("b.wav", 4000);
        let dac = AudioDevice::new("usb.dac".into(), "USB DAC".into()).unwrap();
        let devices: Arc<[AudioDevice]> = Arc::from([dac.clone()]);
        for pause_on_disconnect in [true, false] {
            let mut engine = DirectEngine::start();
            let preference = AudioOutput {
                device: Some(dac.clone()),
                pause_on_disconnect,
            };
            // Only inspect the property of this sink in Null. The real
            // pipeline plays to a clocked fake output throughout.
            let sink = gst::ElementFactory::make("pulsesink").build().unwrap();
            engine.runtime.output_sink = Some(sink.clone());
            engine
                .runtime
                .apply_command(PlaybackCommand::SetAudioOutput(preference.clone()));
            assert!(engine.runtime.routing.target.is_none());
            engine
                .runtime
                .route_output(preference.clone(), devices.clone());
            assert_eq!(sink.property::<String>("device"), dac.id);
            let mode = if pause_on_disconnect {
                RepeatMode::One
            } else {
                RepeatMode::All
            };
            engine.play_until_opened(vec![a.clone(), b.clone()], mode);
            engine.wait_until("playing with a successor before disconnect", |r| {
                r.snapshot.position >= millis(100)
                    && r.queue_state.lock().unwrap().successor_handed_to_pipeline()
            });
            let token = engine.runtime.snapshot.track_token;
            let position = engine.runtime.snapshot.position;
            engine
                .runtime
                .route_output(preference.clone(), Arc::default());
            engine.wait_until("fallback seek", |r| !r.restarting() && !r.seek_pending());
            assert!(sink.property::<Option<String>>("device").is_none());
            let expected = if pause_on_disconnect {
                PlaybackState::Paused
            } else {
                PlaybackState::Playing
            };
            assert_eq!(engine.runtime.snapshot.state, expected);
            assert!(
                engine.runtime.snapshot.position
                    >= position.saturating_sub(Duration::from_millis(25))
            );
            engine.runtime.route_output(preference, devices.clone());
            engine.wait_until("reconnected", |r| !r.restarting() && !r.seek_pending());
            assert_eq!(sink.property::<String>("device"), dac.id);
            assert_eq!(engine.runtime.snapshot.state, expected);
            assert_eq!(engine.runtime.snapshot.track_token, token);
            assert_eq!(engine.runtime.snapshot.current.as_ref(), Some(&a));
            engine
                .runtime
                .apply_command(PlaybackCommand::SetAudioOutput(AudioOutput::default()));
            engine.wait_until("system default", |r| !r.restarting() && !r.seek_pending());
            assert!(sink.property::<Option<String>>("device").is_none());
            assert_eq!(engine.runtime.snapshot.state, expected);
            if pause_on_disconnect {
                engine.runtime.apply_command(PlaybackCommand::Play);
            }
            engine.wait_until("gapless successor after output change", |r| {
                r.snapshot.track_token != token
            });
            assert_eq!(
                engine.runtime.snapshot.current.as_ref(),
                Some(if pause_on_disconnect { &a } else { &b })
            );
            assert!(engine.errors().is_empty());
        }
    }

    impl Drop for DirectEngine {
        fn drop(&mut self) {
            // As the engine ends its runs: after a handover in progress,
            // which would deadlock with the state change (see
            // `InputSwitches`).
            let _ = self.runtime.set_pipeline_state(gst::State::Null);
        }
    }

    #[derive(Default)]
    struct HandoverHoldState {
        /// The handover reached the hold, and whether about-to-finish was
        /// in progress then.
        reached: Option<bool>,
        released: bool,
    }

    /// Holds the thread that hands a file over to the pipeline inside the
    /// handover: when the activation of the file's source adds its type
    /// finder, under the locks of uridecodebin3 and with the queue locked.
    #[derive(Default)]
    struct HandoverHold {
        state: Mutex<HandoverHoldState>,
        released: Condvar,
    }

    impl HandoverHold {
        fn new(runtime: &GstPlaybackRuntime, file: &Path) -> Arc<Self> {
            let hold = Arc::new(Self::default());
            let uri = file_uri(file).unwrap();
            let calls = Arc::clone(&runtime.about_to_finish);
            let state = Arc::downgrade(&hold);
            runtime
                .playbin
                .connect("deep-element-added", false, move |values| {
                    let bin = values.get(1)?.get::<gst::Element>().ok()?;
                    let element = values.get(2)?.get::<gst::Element>().ok()?;
                    let is_source = bin.factory().is_some_and(|f| f.name() == "urisourcebin")
                        && bin.property::<Option<String>>("uri").as_deref() == Some(&uri);
                    if is_source && element.factory().is_some_and(|f| f.name() == "typefind") {
                        let in_handover = calls.emitted.load(Ordering::SeqCst)
                            > calls.returned.load(Ordering::SeqCst);
                        state.upgrade()?.hold(in_handover);
                    }
                    None
                });
            hold
        }

        /// On the thread that hands the file over. Gives up after a while,
        /// so that a test that fails does not hold the thread forever.
        fn hold(&self, in_handover: bool) {
            let mut state = self.state.lock().unwrap();
            if state.reached.is_some() {
                return;
            }
            state.reached = Some(in_handover);
            let _released = self
                .released
                .wait_timeout_while(state, TIMEOUT * 2, |state| !state.released)
                .unwrap();
        }

        fn reached(&self) -> Option<bool> {
            self.state.lock().unwrap().reached
        }

        fn release(&self) {
            self.state.lock().unwrap().released = true;
            self.released.notify_all();
        }
    }

    #[test]
    fn direct_engine_teardown_waits_for_a_handover_in_progress() {
        // #309: the teardown changed the pipeline's state to Null while
        // about-to-finish handed over the successor, and deadlocked with it
        // on uridecodebin3's state lock and a stream lock.
        let fixtures = Fixtures::new("teardown-handover");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start();
        let hold = HandoverHold::new(&engine.runtime, &b);
        engine.play_until_opened(vec![a, b], RepeatMode::Off);
        // Not through the runtime, whose queue the handover holds.
        let deadline = Instant::now() + TIMEOUT;
        while hold.reached().is_none() {
            assert!(Instant::now() < deadline, "the handover of B was not held");
            std::thread::sleep(millis(1));
        }
        assert_eq!(hold.reached(), Some(true), "B was not handed over");

        let switches = Arc::clone(&engine.runtime.input_switches);
        let activation = Arc::clone(&engine.runtime.source_activation);
        let calls = Arc::clone(&engine.runtime.about_to_finish);
        let playbin = engine.runtime.playbin.clone();
        let (dropped_tx, dropped) = unbounded();
        let teardown = std::thread::spawn(move || {
            drop(engine);
            let _ = dropped_tx.send(());
        });
        let deadline = Instant::now() + TIMEOUT;
        while !switches.run_end_waits_for_handover() && !activation.run_ends() {
            assert!(
                Instant::now() < deadline,
                "the teardown did not end the run"
            );
            std::thread::sleep(millis(1));
        }
        assert!(
            !activation.run_ends(),
            "the teardown changed the pipeline's state during the handover"
        );
        assert!(dropped.try_recv().is_err());

        hold.release();
        assert_eq!(
            dropped.recv_timeout(TIMEOUT),
            Ok(()),
            "the teardown did not finish once the handover returned"
        );
        teardown.join().unwrap();
        assert_eq!(playbin.current_state(), gst::State::Null);
        assert_eq!(
            calls.returned.load(Ordering::SeqCst),
            calls.emitted.load(Ordering::SeqCst)
        );
    }

    /// Rename `a` and `b` to each other's names on disk.
    fn swap_files(a: &Path, b: &Path) -> PathRenames {
        let swap = a.with_extension("swap");
        std::fs::rename(a, &swap).unwrap();
        std::fs::rename(b, a).unwrap();
        std::fs::rename(&swap, b).unwrap();
        PathRenames::from([
            (a.to_path_buf(), b.to_path_buf()),
            (b.to_path_buf(), a.to_path_buf()),
        ])
    }

    /// The events after the engine acknowledged a rename.
    fn after_remap(events: &[PlaybackEvent]) -> &[PlaybackEvent] {
        let remapped = events
            .iter()
            .position(|event| matches!(event, PlaybackEvent::PathsRemapped))
            .expect("rename acknowledged");
        &events[remapped + 1..]
    }

    /// The track changes and the errors among `events`.
    fn changes_and_errors(
        events: &[PlaybackEvent],
    ) -> (Vec<(PathBuf, usize, TrackChangeKind)>, Vec<PlaybackError>) {
        let mut changes = Vec::new();
        let mut errors = Vec::new();
        for event in events {
            match event {
                PlaybackEvent::TrackChanged {
                    path,
                    queue_index,
                    kind,
                    ..
                } => changes.push((path.clone(), *queue_index, kind.clone())),
                PlaybackEvent::Error(error) => errors.push(error.clone()),
                _ => {}
            }
        }
        (changes, errors)
    }

    impl DirectEngine {
        /// Handle bus messages until the pipeline posts an error, which is
        /// left on the bus, not handled yet.
        #[track_caller]
        fn wait_for_unhandled_error(&mut self) {
            let error = self.handle_messages_until("error", |message| {
                matches!(message.view(), gst::MessageView::Error(_))
            });
            self.bus.post(error).unwrap();
        }

        /// Wait until row `index` plays from `path`, lasting about
        /// `duration`, which identifies the fixture the pipeline reads.
        #[track_caller]
        fn wait_until_playing(&mut self, path: &Path, index: usize, duration: Duration) {
            let uri = file_uri(path);
            let what = format!("row {index} did not play from {}", path.display());
            self.wait_until(&what, |runtime| {
                runtime.snapshot.state == PlaybackState::Playing
                    && runtime.playbin.current_state() == gst::State::Playing
                    && runtime.snapshot.current_queue_index == Some(index)
                    && runtime.snapshot.current.as_deref() == Some(path)
                    && runtime.snapshot.duration.abs_diff(duration) < millis(100)
                    && runtime.playbin.property::<Option<String>>("current-uri") == uri
            });
        }

        fn remap(&mut self, renames: PathRenames) {
            self.runtime
                .apply_command(PlaybackCommand::RemapPaths(Arc::new(renames)));
        }

        /// Wait until what the source of the successor handed over found
        /// is recorded, which the about-to-finish handler does after the
        /// handover. A rename before then finds it not known yet; see
        /// `StreamDurations::opened_files`. Bus messages are left alone, so
        /// an error from the handover stays unhandled.
        #[track_caller]
        fn wait_until_successor_recorded(&self) {
            let deadline = Instant::now() + TIMEOUT;
            while !self
                .runtime
                .stream_durations
                .lock()
                .unwrap()
                .streams
                .get(1)
                .is_some_and(|stream| {
                    stream
                        .opened
                        .as_ref()
                        .is_some_and(|recording| recording.watch.get().is_some())
                })
            {
                assert!(
                    Instant::now() < deadline,
                    "{}",
                    self.report("the successor's file was not recorded")
                );
                std::thread::sleep(millis(1));
            }
        }
    }

    #[test]
    fn files_renamed_after_the_pipeline_opened_them_play_on() {
        let fixtures = Fixtures::new("rename-after-open");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed_a = fixtures.dir.join("renamed a.wav");
        let renamed_b = fixtures.dir.join("renamed b.wav");
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        let old_b = file_uri(&b);
        engine.wait_until("no successor was handed over", |runtime| {
            runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline()
        });
        engine.wait_until_successor_recorded();
        let started = engine.runtime.snapshot.track_token;
        std::fs::rename(&a, &renamed_a).unwrap();
        std::fs::rename(&b, &renamed_b).unwrap();
        while engine.events.try_recv().is_ok() {}
        engine.remap(PathRenames::from([
            (a, renamed_a.clone()),
            (b, renamed_b.clone()),
        ]));

        assert_eq!(engine.runtime.snapshot.track_token, started);
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(renamed_a.as_path())
        );
        assert_eq!(engine.runtime.restart, None);
        assert!(
            engine
                .runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline(),
            "B stays handed over"
        );
        engine.wait_until("B did not start", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.duration.abs_diff(millis(4_500)) < millis(100)
        });
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(renamed_b.as_path())
        );
        assert_eq!(
            engine
                .runtime
                .playbin
                .property::<Option<String>>("current-uri"),
            old_b,
            "the pipeline reads the file it opened"
        );
        let events: Vec<_> = engine.events.try_iter().collect();
        let (changes, errors) = changes_and_errors(after_remap(&events));
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [(path, 1, TrackChangeKind::Gapless)] if *path == renamed_b
            ),
            "{changes:?}"
        );
    }

    /// Save `path` as a tag save does, through an edited copy that
    /// replaces it, with the same audio.
    fn save_tags(path: &Path) {
        crate::safe_save::rewrite_via_temp_copy(path, |_| Ok(())).unwrap();
    }

    impl DirectEngine {
        /// Play `queue` until its first track has played for 1 s.
        fn play_for_a_second(&mut self, queue: Vec<PathBuf>) {
            self.play_until_opened(queue, RepeatMode::Off);
            self.wait_until("the track did not play for 1 s", |runtime| {
                runtime.snapshot.state == PlaybackState::Playing
                    && runtime.snapshot.position >= millis(1_000)
            });
        }

        /// Apply `renames`, which moved the playing track to `new_path`,
        /// and check that the track plays on from where it was, with no
        /// restart.
        #[track_caller]
        fn remap_and_play_on(&mut self, renames: PathRenames, new_path: &Path) {
            let started = self.runtime.snapshot.track_token;
            let position = self.runtime.snapshot.position;
            while self.events.try_recv().is_ok() {}
            self.remap(renames);

            assert_eq!(self.runtime.snapshot.track_token, started);
            assert_eq!(self.runtime.restart, None);
            assert_eq!(self.runtime.playbin.current_state(), gst::State::Playing);
            assert_eq!(self.runtime.snapshot.current.as_deref(), Some(new_path));
            let mut lowest = position;
            self.wait_until("the track did not play on", |runtime| {
                lowest = lowest.min(runtime.snapshot.position);
                runtime.snapshot.position >= position + millis(500)
            });
            assert_eq!(lowest, position, "the track did not start over");
            assert_eq!(self.runtime.snapshot.track_token, started);
            let events: Vec<_> = self.events.try_iter().collect();
            let (changes, errors) = changes_and_errors(after_remap(&events));
            assert!(errors.is_empty(), "{errors:?}");
            assert!(changes.is_empty(), "{changes:?}");
        }
    }

    #[test]
    fn playing_track_saved_and_renamed_plays_on() {
        let fixtures = Fixtures::new("save-rename-current");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed = fixtures.dir.join("renamed a.wav");
        let mut engine = DirectEngine::start();
        engine.play_for_a_second(vec![a.clone(), b]);
        let opened = file_id(&a);
        save_tags(&a);
        assert_ne!(file_id(&a), opened, "the save replaced A's file");
        std::fs::rename(&a, &renamed).unwrap();
        engine.remap_and_play_on(PathRenames::from([(a, renamed.clone())]), &renamed);
    }

    #[test]
    fn playing_track_renamed_saved_and_renamed_again_plays_on() {
        let fixtures = Fixtures::new("rename-save-rename-current");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed = fixtures.dir.join("renamed a.wav");
        let renamed_again = fixtures.dir.join("renamed again a.wav");
        let mut engine = DirectEngine::start();
        engine.play_for_a_second(vec![a.clone(), b]);
        std::fs::rename(&a, &renamed).unwrap();
        engine.remap_and_play_on(PathRenames::from([(a, renamed.clone())]), &renamed);
        // The save replaces the playing track at its new path.
        save_tags(&renamed);
        std::fs::rename(&renamed, &renamed_again).unwrap();
        engine.remap_and_play_on(
            PathRenames::from([(renamed, renamed_again.clone())]),
            &renamed_again,
        );
    }

    #[test]
    fn playing_track_renamed_after_a_save_of_another_hard_link_plays_on() {
        let fixtures = Fixtures::new("save-link-rename-current");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.dir.join("b.wav");
        std::fs::hard_link(&a, &b).unwrap();
        let other = fixtures.wav("other.wav", 4_500);
        let renamed = fixtures.dir.join("renamed b.wav");
        let mut engine = DirectEngine::start();
        engine.play_for_a_second(vec![b.clone(), other]);
        let opened = file_id(&b);
        // The save splits A off; B, which the pipeline reads, is unchanged.
        save_tags(&a);
        assert_ne!(file_id(&a), opened, "the save replaced A's file");
        assert_eq!(file_id(&b), opened);
        std::fs::rename(&b, &renamed).unwrap();
        engine.remap_and_play_on(PathRenames::from([(b, renamed.clone())]), &renamed);
    }

    #[test]
    fn open_successor_saved_and_renamed_switches_gaplessly() {
        let fixtures = Fixtures::new("save-rename-successor");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed = fixtures.dir.join("renamed b.wav");
        let mut engine = DirectEngine::start();
        let source = engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        let old_b = file_uri(&b);
        engine.wait_until("no successor was handed over", |runtime| {
            runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline()
        });
        engine.wait_until_successor_recorded();
        let started = engine.runtime.snapshot.track_token;
        save_tags(&b);
        assert_eq!(engine.runtime.snapshot.recording_stamp(), FileStamp::of(&a));
        std::fs::rename(&b, &renamed).unwrap();
        while engine.events.try_recv().is_ok() {}
        engine.remap(PathRenames::from([(b, renamed.clone())]));

        assert_eq!(engine.runtime.snapshot.track_token, started);
        assert_eq!(engine.runtime.restart, None, "A does not start over");
        assert_eq!(
            source.current_state(),
            gst::State::Playing,
            "A's source reads on"
        );
        assert!(
            engine
                .runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline(),
            "B stays handed over"
        );
        engine.wait_until("B did not start", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.duration.abs_diff(millis(4_500)) < millis(100)
        });
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(renamed.as_path())
        );
        assert_eq!(
            engine.runtime.snapshot.recording_stamp(),
            FileStamp::of(&renamed)
        );
        assert_eq!(
            engine
                .runtime
                .playbin
                .property::<Option<String>>("current-uri"),
            old_b,
            "the pipeline reads the file it opened"
        );
        let events: Vec<_> = engine.events.try_iter().collect();
        let (changes, errors) = changes_and_errors(after_remap(&events));
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [(path, 1, TrackChangeKind::Gapless)] if *path == renamed
            ),
            "{changes:?}"
        );
    }

    #[test]
    fn current_track_renamed_before_the_pipeline_opened_it_plays_from_its_new_path() {
        // The pipeline opens A's old path after the rename, which reaches
        // the engine before it handles the failure.
        let fixtures = Fixtures::new("rename-before-open");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed = fixtures.dir.join("renamed a.wav");
        std::fs::rename(&a, &renamed).unwrap();
        let mut engine = DirectEngine::start();
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_for_unhandled_error();
        engine.remap(PathRenames::from([(a, renamed.clone())]));

        engine.wait_until_playing(&renamed, 0, millis(4_000));
        let events: Vec<_> = engine.events.try_iter().collect();
        let (changes, errors) = changes_and_errors(after_remap(&events));
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [(path, 0, TrackChangeKind::Manual)] if *path == renamed
            ),
            "{changes:?}"
        );
    }

    #[test]
    fn current_track_swapped_before_the_pipeline_opened_it_plays_the_right_file() {
        // A and B swap names before the pipeline opens A's old path, which
        // then names B, and it starts playing B before the swap reaches the
        // engine.
        let fixtures = Fixtures::new("swap-before-open");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let swap = swap_files(&a, &b);
        let mut engine = DirectEngine::start();
        let source = engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        let started = engine.runtime.snapshot.track_token;
        engine.remap(swap);

        // A now has B's old name.
        engine.wait_until_playing(&b, 0, millis(4_000));
        assert_ne!(engine.runtime.snapshot.track_token, started);
        assert_ne!(
            engine.file_source(&b),
            source,
            "the pipeline opened A again"
        );
        let events: Vec<_> = engine.events.try_iter().collect();
        let (changes, errors) = changes_and_errors(after_remap(&events));
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [(path, 0, TrackChangeKind::Manual)] if *path == b
            ),
            "{changes:?}"
        );
    }

    #[test]
    fn successor_renamed_before_its_handover_plays_gaplessly_from_its_new_path() {
        // The pipeline is given B's old path after the rename, which reaches
        // the engine before it handles the failure.
        let fixtures = Fixtures::new("rename-before-handover");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let renamed = fixtures.dir.join("renamed b.wav");
        std::fs::rename(&b, &renamed).unwrap();
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a.clone(), b.clone(), c], RepeatMode::Off);
        engine.wait_for_unhandled_error();
        engine.wait_until_successor_recorded();
        engine.remap(PathRenames::from([(b, renamed.clone())]));
        assert!(
            !engine
                .runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline(),
            "B's old path was dropped from the pipeline"
        );

        engine.wait_until_playing(&renamed, 1, millis(4_500));
        let (changes, errors) = changes_and_errors(&engine.events.try_iter().collect::<Vec<_>>());
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [.., (path, 1, TrackChangeKind::Gapless)] if *path == renamed
            ),
            "{changes:?}"
        );
        assert!(
            changes
                .iter()
                .all(|(path, _, _)| *path == a || *path == renamed),
            "{changes:?}"
        );
    }

    #[test]
    fn successor_swapped_before_its_handover_plays_gaplessly_from_its_new_path() {
        // B and C swap names before B's old path, which then names C, is
        // handed over.
        let fixtures = Fixtures::new("swap-before-handover");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let swap = swap_files(&b, &c);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a.clone(), b.clone(), c.clone()], RepeatMode::Off);
        engine.wait_until("no successor was handed over", |runtime| {
            runtime
                .queue_state
                .lock()
                .unwrap()
                .successor_handed_to_pipeline()
        });
        engine.wait_until_successor_recorded();
        engine.remap(swap);

        // B now has C's old name and is row 1.
        engine.wait_until_playing(&c, 1, millis(4_500));
        let (changes, errors) = changes_and_errors(&engine.events.try_iter().collect::<Vec<_>>());
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [.., (path, 1, TrackChangeKind::Gapless)] if *path == c
            ),
            "{changes:?}"
        );
        assert!(
            changes.iter().all(|(path, _, _)| *path == a || *path == c),
            "{changes:?}"
        );
    }

    #[test]
    fn repeat_one_replays_gaplessly_from_the_new_path_of_a_track_renamed_while_it_plays() {
        // The pipeline opened A before the rename, and is given A's old path
        // again for the replay after it.
        let fixtures = Fixtures::new("rename-repeat-one");
        let a = fixtures.wav("a.wav", 4_000);
        let renamed = fixtures.dir.join("renamed a.wav");
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a.clone()], RepeatMode::One);
        let started = engine.runtime.snapshot.track_token;
        std::fs::rename(&a, &renamed).unwrap();
        engine.wait_for_unhandled_error();
        engine.wait_until_successor_recorded();
        engine.remap(PathRenames::from([(a, renamed.clone())]));
        assert_eq!(
            engine.runtime.snapshot.track_token, started,
            "A plays on from the file it has open"
        );
        assert!(
            engine.runtime.restart.is_some(),
            "A restarts where it plays, without its old path's replay"
        );

        engine.wait_until("the replay did not start", |runtime| {
            runtime.snapshot.track_token != started
        });
        engine.wait_until_playing(&renamed, 0, millis(4_000));
        let events: Vec<_> = engine.events.try_iter().collect();
        let (changes, errors) = changes_and_errors(after_remap(&events));
        assert!(errors.is_empty(), "{errors:?}");
        assert!(
            matches!(
                changes.as_slice(),
                [(path, 0, TrackChangeKind::Gapless)] if *path == renamed
            ),
            "{changes:?}"
        );
    }

    #[test]
    fn current_track_found_missing_before_its_rename_arrived_plays_from_its_new_path() {
        // The engine handles the failure to open A's old path before the
        // rename reaches it, as it does when the rename follows Play.
        for queue_b in [false, true] {
            let fixtures = Fixtures::new(&format!("missing-before-rename-{queue_b}"));
            let a = fixtures.wav("a.wav", 4_000);
            let b = fixtures.wav("b.wav", 4_500);
            let renamed = fixtures.dir.join("renamed a.wav");
            std::fs::rename(&a, &renamed).unwrap();
            let mut engine = Engine::start();
            let queue = if queue_b {
                vec![a.clone(), b]
            } else {
                vec![a.clone()]
            };
            engine.send(PlaybackCommand::LoadQueue(queue));
            engine.send(PlaybackCommand::Play);
            let error = engine.wait_for_errors(1);
            assert_eq!(error.path.as_deref(), Some(a.as_path()));
            let outcome = if queue_b {
                PlaybackErrorOutcome::Skipped
            } else {
                PlaybackErrorOutcome::Stopped
            };
            assert_eq!(error.outcome, outcome);
            let changes = engine.changes.len();

            engine.send(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (a, renamed.clone()),
            ]))));
            assert_change(
                &engine.wait_for_changes(changes + 1),
                &renamed,
                0,
                Expect::Manual,
            );
            engine.wait_for_playing(0, millis(4_000));
            assert_eq!(engine.snapshot.state, PlaybackState::Playing);
            assert_eq!(engine.snapshot.current.as_deref(), Some(renamed.as_path()));
            assert_eq!(engine.errors.len(), 1, "{:?}", engine.errors);
        }
    }

    #[test]
    fn sources_find_the_type_of_their_files_only_once_activated() {
        // urisourcebin starts to find the type of a file while it changes
        // state. Once found, it sets up a parsebin, which can deadlock with
        // the thread that changes its state (GStreamer issue 4472). The
        // engine's own state changes and handovers must hold it back.
        let fixtures = Fixtures::new("activation-race");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start();
        let first = race_type_finding_with_activation(&engine.runtime.playbin, &a);
        let second = race_type_finding_with_activation(&engine.runtime.playbin, &b);
        // The state change of the pipeline activates A's source.
        engine.play_until_opened(vec![a, b], RepeatMode::Off);
        assert_eq!(
            *first.lock().unwrap(),
            Some(ActivationRace::TypeFindingHeld)
        );
        // The successor handed over in about-to-finish activates B's.
        engine.wait_until("B did not start", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.duration.abs_diff(millis(4_500)) < millis(100)
        });
        assert_eq!(
            *second.lock().unwrap(),
            Some(ActivationRace::TypeFindingHeld)
        );
    }

    /// How a state change of the engine met a source that a
    /// `TypeFoundHold` holds while it sets up the type of its file.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum TypeFoundRace {
        /// The state change waited for the setup to end.
        StateChangeWaited,
        /// The state change started, and can reach the `parsebin` that
        /// `urisourcebin` sets up for the source once it goes on.
        StateChangeStarted,
        /// Neither happened within `RACE_TIMEOUT`.
        Neither,
    }

    /// How long a `TypeFoundHold` holds a source at most.
    const RACE_TIMEOUT: Duration = Duration::from_secs(10);

    #[derive(Default)]
    struct TypeFoundHoldState {
        /// The source found the type of its file and waits.
        reached: bool,
        /// The test sends the state change.
        armed: bool,
        race: Option<TypeFoundRace>,
    }

    /// Holds the type finder of the source that reads a file in its
    /// `have-type` signal, before `urisourcebin` sets up a `parsebin` for
    /// it, and once armed, until the engine's next state change starts or
    /// waits for it.
    #[derive(Default)]
    struct TypeFoundHold {
        state: Mutex<TypeFoundHoldState>,
    }

    impl TypeFoundHold {
        fn new(engine: &Engine, file: &Path) -> Arc<Self> {
            let hold = Arc::new(Self::default());
            let uri = file_uri(file).unwrap();
            let source = Arc::clone(&hold);
            let playbin = engine.playbin.downgrade();
            let activation = Arc::clone(&engine.activation);
            engine
                .playbin
                .connect("deep-element-added", false, move |values| {
                    let bin = values.get(1)?.get::<gst::Element>().ok()?;
                    let element = values.get(2)?.get::<gst::Element>().ok()?;
                    let is_source = bin.factory().is_some_and(|f| f.name() == "urisourcebin")
                        && bin.property::<Option<String>>("uri").as_deref() == Some(&uri);
                    if !is_source || element.factory().is_none_or(|f| f.name() != "typefind") {
                        return None;
                    }
                    let source = Arc::clone(&source);
                    let playbin = playbin.clone();
                    let activation = Arc::clone(&activation);
                    // Connected before urisourcebin's handler, which sets up
                    // the parsebin.
                    element.connect("have-type", false, move |_| {
                        let playbin = playbin.upgrade()?;
                        source.hold(&playbin, &activation);
                        None
                    });
                    None
                });
            hold
        }

        fn hold(&self, playbin: &gst::Element, activation: &SourceActivation) {
            {
                let mut state = self.state.lock().unwrap();
                if state.reached {
                    return;
                }
                state.reached = true;
            }
            let deadline = Instant::now() + RACE_TIMEOUT;
            let race = loop {
                if self.state.lock().unwrap().armed {
                    if activation.state_change_waits() {
                        break TypeFoundRace::StateChangeWaited;
                    }
                    if (playbin.current_state(), playbin.pending_state())
                        != (gst::State::Playing, gst::State::VoidPending)
                    {
                        break TypeFoundRace::StateChangeStarted;
                    }
                }
                if Instant::now() >= deadline {
                    break TypeFoundRace::Neither;
                }
                std::thread::sleep(Duration::from_millis(1));
            };
            self.state.lock().unwrap().race = Some(race);
        }

        fn reached(&self) -> bool {
            self.state.lock().unwrap().reached
        }

        fn arm(&self) {
            self.state.lock().unwrap().armed = true;
        }

        fn race(&self) -> Option<TypeFoundRace> {
            self.state.lock().unwrap().race
        }
    }

    #[test]
    fn state_changes_wait_for_a_source_that_sets_up_the_type_of_its_file() {
        // Once a source has found the type of its file, its streaming thread
        // sets up a parsebin, which deadlocks with a state change of the
        // pipeline that reaches the new parsebin (GStreamer issue 4472).
        // The successor's source finds its type after the handover that
        // activated it has returned, when the engine can change the
        // pipeline's state again, as for the seek restart's Playing.
        let fixtures = Fixtures::new("type-found");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = TypeFoundHold::new(&engine, &b);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("B's source did not find its type", |_| hold.reached());
        engine.wait_until("the pipeline did not reach Playing", |engine| {
            (
                engine.playbin.current_state(),
                engine.playbin.pending_state(),
            ) == (gst::State::Playing, gst::State::VoidPending)
        });
        hold.arm();
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("the hold did not end", |_| hold.race().is_some());
        assert_eq!(hold.race(), Some(TypeFoundRace::StateChangeWaited));
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    /// How a `TypeFindingHold` holds the type finder of a source.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum FindingHold {
        /// Until the test releases it, as a read of a slow mount that does
        /// not return holds it. The end of the run waits for it too, as
        /// GStreamer waits for the streaming thread of a source it stops.
        Stuck,
        /// Forever, in a block of its pad, which only the end of the run
        /// flushes: the type finder never goes on by itself.
        Blocked,
    }

    #[derive(Default)]
    struct TypeFindingHoldState {
        /// The hold was set up. Later sources of the file are not held.
        watched: bool,
        /// The type finder reached the hold.
        reached: bool,
        released: bool,
    }

    /// Holds the type finder of the first source that reads a file, once
    /// `SourceActivation` has let it go: at the start of its stream, before
    /// it reads the file to find the type and long before it sets up what
    /// it found.
    #[derive(Default)]
    struct TypeFindingHold {
        state: Mutex<TypeFindingHoldState>,
        released: Condvar,
    }

    impl TypeFindingHold {
        fn new(engine: &Engine, file: &Path, how: FindingHold) -> Arc<Self> {
            let hold = Arc::new(Self::default());
            let uri = file_uri(file).unwrap();
            let state = Arc::downgrade(&hold);
            engine
                .playbin
                .connect("deep-element-added", false, move |values| {
                    let bin = values.get(1)?.get::<gst::Element>().ok()?;
                    let element = values.get(2)?.get::<gst::Element>().ok()?;
                    let is_source = bin.factory().is_some_and(|f| f.name() == "urisourcebin")
                        && bin.property::<Option<String>>("uri").as_deref() == Some(&uri);
                    if !is_source || element.factory().is_none_or(|f| f.name() != "typefind") {
                        return None;
                    }
                    let hold = state.upgrade()?;
                    if std::mem::replace(&mut hold.state.lock().unwrap().watched, true) {
                        return None;
                    }
                    // Added after the probe of `SourceActivation`, which
                    // lets a blocking probe go first.
                    let probe = match how {
                        FindingHold::Stuck => gst::PadProbeType::EVENT_DOWNSTREAM,
                        FindingHold::Blocked => {
                            gst::PadProbeType::BLOCK | gst::PadProbeType::EVENT_DOWNSTREAM
                        }
                    };
                    let hold = Arc::downgrade(&hold);
                    element.static_pad("src")?.add_probe(probe, move |_, info| {
                        let stream_start = matches!(
                            &info.data,
                            Some(gst::PadProbeData::Event(event))
                                if event.type_() == gst::EventType::StreamStart
                        );
                        match hold.upgrade().filter(|_| stream_start) {
                            Some(hold) => hold.hold(how),
                            None => gst::PadProbeReturn::Pass,
                        }
                    });
                    None
                });
            hold
        }

        /// On the type finder's streaming thread.
        fn hold(&self, how: FindingHold) -> gst::PadProbeReturn {
            let mut state = self.state.lock().unwrap();
            if std::mem::replace(&mut state.reached, true) {
                return gst::PadProbeReturn::Pass;
            }
            match how {
                FindingHold::Stuck => {
                    let _released = self
                        .released
                        .wait_while(state, |state| !state.released)
                        .unwrap();
                    gst::PadProbeReturn::Ok
                }
                FindingHold::Blocked => gst::PadProbeReturn::Ok,
            }
        }

        fn reached(&self) -> bool {
            self.state.lock().unwrap().reached
        }

        fn release(&self) {
            self.state.lock().unwrap().released = true;
            self.released.notify_all();
        }
    }

    impl Engine {
        /// Play `queue` until `hold` holds the type finder of the second
        /// track's source, which about-to-finish handed over, and the
        /// pipeline plays.
        #[track_caller]
        fn play_until_finding_held(&mut self, queue: Vec<PathBuf>, hold: &TypeFindingHold) {
            self.send(PlaybackCommand::LoadQueue(queue));
            self.send(PlaybackCommand::Play);
            self.wait_until("the successor's source did not start", |_| hold.reached());
            self.wait_until("the pipeline did not reach Playing", |engine| {
                (
                    engine.playbin.current_state(),
                    engine.playbin.pending_state(),
                ) == (gst::State::Playing, gst::State::VoidPending)
                    && engine.snapshot.state == PlaybackState::Playing
            });
        }

        /// Send `command` while the successor's source is held by a stuck
        /// `hold`, and release it once the command has started to end the
        /// run, which waits for the source's streaming thread.
        #[track_caller]
        fn end_run_while_finding_stuck(
            &mut self,
            command: PlaybackCommand,
            hold: &TypeFindingHold,
        ) {
            self.send(command);
            let activation = Arc::clone(&self.activation);
            self.wait_until("the command did not end the run", |_| activation.run_ends());
            hold.release();
        }
    }

    #[test]
    fn pause_and_play_do_not_wait_for_a_successor_that_finds_its_type() {
        // A successor's source finds the type of its file on its own thread
        // once it has been handed over, which takes as long as its reads
        // do. Only the setup that follows conflicts with a state change.
        let fixtures = Fixtures::new("finding-pause");
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = TypeFindingHold::new(&engine, &b, FindingHold::Stuck);
        engine.play_until_finding_held(vec![a, b.clone()], &hold);
        // B's source stays held until the commands have taken effect.
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::SetVolume(0.5));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not resume", |engine| {
            engine.snapshot.state == PlaybackState::Playing && engine.snapshot.position_advancing
        });
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause again", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        assert!((engine.snapshot.volume - 0.5).abs() < f32::EPSILON);
        hold.release();
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    /// Plays A (6 s) into the window, where its successor B (4.5 s) gets
    /// stuck finding its type, and ends the run with `command`. Returns the
    /// fixtures, which the tracks live as long as, the engine and the paths
    /// of A and B.
    fn end_a_run_while_a_successor_finds_its_type(
        tag: &str,
        command: PlaybackCommand,
    ) -> (Fixtures, Engine, PathBuf, PathBuf) {
        let fixtures = Fixtures::new(tag);
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = TypeFindingHold::new(&engine, &b, FindingHold::Stuck);
        engine.play_until_finding_held(vec![a.clone(), b.clone()], &hold);
        engine.end_run_while_finding_stuck(command, &hold);
        (fixtures, engine, a, b)
    }

    #[test]
    fn stop_while_a_successor_finds_its_type_stops_once_its_source_stops() {
        let (_fixtures, mut engine, a, b) =
            end_a_run_while_a_successor_finds_its_type("finding-stop", PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(6_000));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn next_while_a_successor_finds_its_type_plays_it_once_its_source_stops() {
        let (_fixtures, mut engine, _, b) =
            end_a_run_while_a_successor_finds_its_type("finding-next", PlaybackCommand::Next);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Manual);
        engine.wait_for_playing(1, millis(4_500));
        engine.wait_until("B did not play", |engine| {
            engine.snapshot.state == PlaybackState::Playing && engine.snapshot.position_advancing
        });
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn seek_while_a_successor_finds_its_type_lands_once_its_source_stops() {
        // The seek restarts the run, which was handed B.
        let (_fixtures, mut engine, a, b) = end_a_run_while_a_successor_finds_its_type(
            "finding-seek",
            PlaybackCommand::Seek(millis(3_000)),
        );
        engine.wait_until("the seek did not land", |engine| !engine.seeked.is_empty());
        assert!(
            engine.seeked[0].abs_diff(millis(3_000)) < millis(100),
            "{:?}",
            engine.seeked
        );
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn a_successor_that_never_finds_its_type_holds_no_command() {
        // The type finder never goes on by itself. Commands that keep the
        // run take effect at once, and the end of the run stops the source.
        let fixtures = Fixtures::new("finding-never");
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = TypeFindingHold::new(&engine, &b, FindingHold::Blocked);
        engine.play_until_finding_held(vec![a.clone(), b.clone()], &hold);
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not resume", |engine| {
            engine.snapshot.state == PlaybackState::Playing && engine.snapshot.position_advancing
        });
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        // The next run hands B over again, with a source that is not held.
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(6_000));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    /// How the setup of what a successor's source found met a state change
    /// of the engine that it found the type during.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum SetupRace {
        /// The setup waited for the state change to return.
        SetupWaited,
        /// `urisourcebin` set up a `parsebin` during the state change,
        /// which can reach it and deadlock with it.
        SetUp,
        /// Neither happened within `RACE_TIMEOUT`.
        Neither,
    }

    #[test]
    fn a_source_sets_up_the_type_of_its_file_only_once_a_state_change_has_returned() {
        // The order of the seek restart's stall: the successor's source
        // found its type while the engine set the pipeline playing.
        let fixtures = Fixtures::new("setup-waits");
        let a = fixtures.wav("a.wav", 6_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = TypeFindingHold::new(&engine, &b, FindingHold::Stuck);
        engine.play_until_finding_held(vec![a, b.clone()], &hold);
        // Inside the engine's Pause, once it changes the state of B's
        // source, let B's type finder go and see what comes first.
        let race = Arc::new(Mutex::new(None));
        let recorded = Arc::clone(&race);
        let activation = Arc::clone(&engine.activation);
        let released = Arc::clone(&hold);
        let file = b.clone();
        let bus = engine.playbin.bus().unwrap();
        bus.enable_sync_message_emission();
        bus.connect_sync_message(None, move |_, message| {
            let gst::MessageView::StateChanged(change) = message.view() else {
                return;
            };
            let source = message
                .src()
                .and_then(|src| src.downcast_ref::<gst::Element>())
                .filter(|element| {
                    element
                        .factory()
                        .is_some_and(|f| f.name() == crate::playback::file_source::FACTORY_NAME)
                        && input_file(Some(element.upcast_ref())).as_deref() == Some(file.as_path())
                });
            if source.is_none()
                || (change.old(), change.current()) != (gst::State::Playing, gst::State::Paused)
                || recorded.lock().unwrap().is_some()
            {
                return;
            }
            let urisourcebin = source.unwrap().parent().and_downcast::<gst::Bin>();
            released.release();
            let deadline = Instant::now() + RACE_TIMEOUT;
            let outcome = loop {
                if activation.setup_waits() {
                    break SetupRace::SetupWaited;
                }
                let set_up = urisourcebin.as_ref().is_some_and(|bin| {
                    bin.iterate_elements()
                        .into_iter()
                        .filter_map(Result::ok)
                        .any(|element| element.factory().is_some_and(|f| f.name() == "parsebin"))
                });
                if set_up {
                    break SetupRace::SetUp;
                }
                if Instant::now() >= deadline {
                    break SetupRace::Neither;
                }
                std::thread::sleep(millis(1));
            };
            *recorded.lock().unwrap() = Some(outcome);
        });
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("the race did not end", |_| race.lock().unwrap().is_some());
        assert_eq!(*race.lock().unwrap(), Some(SetupRace::SetupWaited));
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    /// How long a `SwitchHold` holds the state change it released the
    /// successor in, to see what uridecodebin3 does with it.
    const SWITCH_RACE_TIMEOUT: Duration = Duration::from_secs(2);

    /// How uridecodebin3's switch of its input to a successor met the state
    /// change of the engine that a `SwitchHold` released the successor in.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum SwitchRace {
        /// The engine held the successor back until its state change had
        /// returned.
        HeldBack,
        /// uridecodebin3 switched to the successor during the state change,
        /// which can deadlock.
        Switched,
        /// Neither happened within `TIMEOUT`.
        Neither,
    }

    /// Where in its state change the engine releases a held successor.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum ReleaseIn {
        /// While it deactivates the output of uridecodebin3, on the way
        /// down to Ready.
        Deactivation,
        /// Once decodebin3 inside uridecodebin3 has reached Playing.
        Playing,
    }

    #[derive(Default)]
    struct SwitchHoldState {
        /// The block of the successor's first buffer, before it reaches the
        /// output of its `urisourcebin`.
        block: Option<(gst::Pad, gst::PadProbeId)>,
        /// The block was set up. Later runs that read the file are not held.
        blocked: bool,
        /// The first buffer reached the block.
        reached: bool,
        /// The output pad of the successor's `urisourcebin`.
        output: Option<gst::Pad>,
        /// uridecodebin3 linked the output: it switches to the successor.
        switching: bool,
        release_in: Option<ReleaseIn>,
        race: Option<SwitchRace>,
    }

    /// Holds the first buffer of the successor that reads a file before
    /// uridecodebin3 sees it, so the input switch to the successor waits,
    /// and releases it inside the engine's next state change of
    /// uridecodebin3, once armed.
    #[derive(Default)]
    struct SwitchHold {
        state: Mutex<SwitchHoldState>,
    }

    impl SwitchHold {
        /// Hold the successor that reads `file` in the pipeline `playbin`.
        fn new(playbin: &gst::Element, file: &Path) -> Arc<Self> {
            let hold = Arc::new(Self::default());
            let reads_file = {
                let file = file.to_path_buf();
                move |bin: &gst::Element| {
                    bin.factory()
                        .is_some_and(|factory| factory.name() == "urisourcebin")
                        && input_file(Some(bin.upcast_ref())).as_ref() == Some(&file)
                }
            };
            let state = Arc::downgrade(&hold);
            playbin.connect("deep-element-added", false, move |values| {
                let element = values.get(2)?.get::<gst::Element>().ok()?;
                let hold = state.upgrade()?;
                if reads_file(&element) {
                    element.connect_pad_added(move |_, pad| hold.watch_output(pad));
                }
                None
            });
            hold
        }

        fn watch_output(self: &Arc<Self>, pad: &gst::Pad) {
            // The pad that feeds the output, the source pad of the
            // multiqueue of `urisourcebin`, which carries no other blocks.
            if let Some(feed) = pad
                .downcast_ref::<gst::GhostPad>()
                .and_then(gst::prelude::ProxyPadExt::internal)
                .and_then(|internal| internal.peer())
            {
                self.block(&feed);
            }
            self.state.lock().unwrap().output = Some(pad.clone());
            let hold = Arc::downgrade(self);
            // uridecodebin3 links the output inside its switch, holding its
            // play items lock and before it takes its state lock.
            pad.connect_linked(move |_, _| {
                if let Some(hold) = hold.upgrade() {
                    hold.state.lock().unwrap().switching = true;
                }
            });
        }

        fn block(self: &Arc<Self>, pad: &gst::Pad) {
            let mut state = self.state.lock().unwrap();
            if std::mem::replace(&mut state.blocked, true) {
                return;
            }
            let hold = Arc::downgrade(self);
            let probe = pad
                .add_probe(
                    gst::PadProbeType::BLOCK | gst::PadProbeType::BUFFER,
                    move |_, _| {
                        if let Some(hold) = hold.upgrade() {
                            hold.state.lock().unwrap().reached = true;
                        }
                        gst::PadProbeReturn::Ok
                    },
                )
                .unwrap();
            state.block = Some((pad.clone(), probe));
        }

        fn reached(&self) -> bool {
            self.state.lock().unwrap().reached
        }

        fn race(&self) -> Option<SwitchRace> {
            self.state.lock().unwrap().race
        }

        /// Release the successor inside the next state change of the
        /// uridecodebin3 of `playbin`, in `release_in`.
        fn arm(self: &Arc<Self>, playbin: &gst::Element, release_in: ReleaseIn) {
            self.state.lock().unwrap().release_in = Some(release_in);
            let hold = Arc::downgrade(self);
            match release_in {
                ReleaseIn::Deactivation => on_output_deactivation(playbin, move || {
                    if let Some(hold) = hold.upgrade() {
                        hold.release_in(ReleaseIn::Deactivation);
                    }
                }),
                ReleaseIn::Playing => {
                    let bus = playbin.bus().unwrap();
                    bus.enable_sync_message_emission();
                    bus.connect_sync_message(None, move |_, message| {
                        let gst::MessageView::StateChanged(change) = message.view() else {
                            return;
                        };
                        let decodebin = message
                            .src()
                            .and_then(|src| src.downcast_ref::<gst::Element>())
                            .and_then(gst::Element::factory)
                            .is_some_and(|factory| factory.name() == "decodebin3");
                        if decodebin && change.current() == gst::State::Playing {
                            if let Some(hold) = hold.upgrade() {
                                hold.release_in(ReleaseIn::Playing);
                            }
                        }
                    });
                }
            }
        }

        /// On the thread that changes the state, inside the state change:
        /// release the successor, and wait until uridecodebin3 switches to
        /// it or the engine holds it back.
        fn release_in(&self, point: ReleaseIn) {
            let (block, output) = {
                let mut state = self.state.lock().unwrap();
                if state.release_in != Some(point) {
                    return;
                }
                state.release_in = None;
                (state.block.take(), state.output.clone())
            };
            let internal = output
                .and_then(|output| output.downcast::<gst::GhostPad>().ok())
                .and_then(|output| output.internal());
            // Runs in a callback of GStreamer, so it records instead of
            // panicking.
            let (Some((pad, probe)), Some(internal)) = (block, internal) else {
                self.state.lock().unwrap().race = Some(SwitchRace::Neither);
                return;
            };
            pad.remove_probe(probe);
            let deadline = Instant::now() + SWITCH_RACE_TIMEOUT;
            let race = loop {
                if self.state.lock().unwrap().switching {
                    break SwitchRace::Switched;
                }
                if internal.is_blocking() {
                    break SwitchRace::HeldBack;
                }
                if Instant::now() >= deadline {
                    break SwitchRace::Neither;
                }
                std::thread::sleep(millis(1));
            };
            self.state.lock().unwrap().race = Some(race);
        }
    }

    /// Call `deactivating` on the thread that deactivates the outputs of the
    /// uridecodebin3 of `playbin`, inside the state change of uridecodebin3
    /// to Ready. A deactivated pad drops its caps. A bin deactivates its
    /// outputs first: after uridecodebin3 has marked itself as shutting
    /// down, and before its children change state.
    fn on_output_deactivation(
        playbin: &gst::Element,
        deactivating: impl Fn() + Clone + Send + Sync + 'static,
    ) {
        let uridecodebin = playbin
            .clone()
            .downcast::<gst::Bin>()
            .unwrap()
            .iterate_recurse()
            .into_iter()
            .filter_map(Result::ok)
            .find(|element| {
                element
                    .factory()
                    .is_some_and(|factory| factory.name() == "uridecodebin3")
            })
            .expect("uridecodebin3");
        for pad in uridecodebin.src_pads() {
            let deactivating = deactivating.clone();
            pad.connect_notify(Some("caps"), move |pad, _| {
                if pad.current_caps().is_none() {
                    deactivating();
                }
            });
        }
    }

    /// Whether the end of the stream of every output of the source that
    /// reads `file` in `playbin` has passed the output, so uridecodebin3
    /// can switch to the successor at once.
    fn source_drained(playbin: &gst::Element, file: &Path) -> bool {
        playbin
            .clone()
            .downcast::<gst::Bin>()
            .unwrap()
            .iterate_recurse()
            .into_iter()
            .filter_map(Result::ok)
            .find(|element| {
                element
                    .factory()
                    .is_some_and(|factory| factory.name() == "urisourcebin")
                    && input_file(Some(element.upcast_ref())).as_deref() == Some(file)
            })
            .is_some_and(|source| {
                let outputs = source.src_pads();
                !outputs.is_empty()
                    && outputs
                        .iter()
                        .all(|output| output.sticky_event::<gst::event::Eos>(0).is_some())
            })
    }

    impl Engine {
        /// Play `queue` until `hold` holds the successor of the first track,
        /// and the first track has drained, so that uridecodebin3 switches
        /// to the successor as soon as it gets the successor's data.
        #[track_caller]
        fn play_until_switch_held(&mut self, queue: Vec<PathBuf>, hold: &SwitchHold) {
            let first = queue[0].clone();
            self.play_until_successor_held(queue, hold);
            let playbin = self.playbin.clone();
            self.wait_until("the first track did not drain", |_| {
                source_drained(&playbin, &first)
            });
        }

        /// Play `queue` until `hold` holds the successor of the first track.
        #[track_caller]
        fn play_until_successor_held(&mut self, queue: Vec<PathBuf>, hold: &SwitchHold) {
            self.send(PlaybackCommand::LoadQueue(queue));
            self.send(PlaybackCommand::Play);
            self.wait_until("the successor was not held", |_| hold.reached());
        }
    }

    /// Holds the end of the stream of the first source that reads a file,
    /// before the source announces that it is about to finish, and
    /// releases it inside the engine's next state change to Ready, once
    /// armed.
    #[derive(Default)]
    struct EndOfStreamHold {
        /// The block of the end of stream and whether it was reached.
        block: Mutex<(Option<(gst::Pad, gst::PadProbeId)>, bool)>,
        /// What the about-to-finish callback did with the released end.
        handover: Mutex<Option<Handover>>,
    }

    /// What the engine's about-to-finish callback did when the end of the
    /// stream that an `EndOfStreamHold` held was released inside a state
    /// change to Ready.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum Handover {
        /// The callback returned during the state change.
        Returned,
        /// The callback did not return within `SWITCH_RACE_TIMEOUT`: it
        /// waits for the state change.
        Waiting,
    }

    impl EndOfStreamHold {
        fn new(playbin: &gst::Element, file: &Path) -> Arc<Self> {
            let hold = Arc::new(Self::default());
            let file = file.to_path_buf();
            let state = Arc::downgrade(&hold);
            playbin.connect("deep-element-added", false, move |values| {
                let bin = values.get(1)?.get::<gst::Element>().ok()?;
                let element = values.get(2)?.get::<gst::Element>().ok()?;
                let parses_file = element
                    .factory()
                    .is_some_and(|factory| factory.name() == "parsebin")
                    && input_file(Some(bin.upcast_ref())).as_ref() == Some(&file);
                if parses_file {
                    let hold = state.upgrade()?;
                    // Connected before urisourcebin's own handler, whose probe
                    // announces about-to-finish at the end of the stream.
                    element.connect_pad_added(move |_, pad| hold.block(pad));
                }
                None
            });
            hold
        }

        fn block(self: &Arc<Self>, pad: &gst::Pad) {
            let mut block = self.block.lock().unwrap();
            if block.0.is_some() || block.1 {
                return;
            }
            let hold = Arc::downgrade(self);
            let probe = pad
                .add_probe(
                    gst::PadProbeType::BLOCK | gst::PadProbeType::EVENT_DOWNSTREAM,
                    move |_, info| match &info.data {
                        Some(gst::PadProbeData::Event(event))
                            if event.type_() == gst::EventType::Eos =>
                        {
                            if let Some(hold) = hold.upgrade() {
                                hold.block.lock().unwrap().1 = true;
                            }
                            gst::PadProbeReturn::Ok
                        }
                        _ => gst::PadProbeReturn::Pass,
                    },
                )
                .unwrap();
            block.0 = Some((pad.clone(), probe));
        }

        fn reached(&self) -> bool {
            self.block.lock().unwrap().1
        }

        fn handover(&self) -> Option<Handover> {
            *self.handover.lock().unwrap()
        }

        /// Release the end of stream inside the engine's next state change
        /// of `playbin` to Ready, and see whether the about-to-finish
        /// callback, which `calls` counts, returns during it.
        fn arm(self: &Arc<Self>, playbin: &gst::Element, calls: &Arc<AboutToFinishCalls>) {
            let hold = Arc::downgrade(self);
            let calls = Arc::clone(calls);
            on_output_deactivation(playbin, move || {
                let Some(hold) = hold.upgrade() else {
                    return;
                };
                let Some((pad, probe)) = hold.block.lock().unwrap().0.take() else {
                    return;
                };
                let emitted = calls.emitted.load(Ordering::SeqCst);
                pad.remove_probe(probe);
                let deadline = Instant::now() + SWITCH_RACE_TIMEOUT;
                let handover = loop {
                    if calls.emitted.load(Ordering::SeqCst) > emitted
                        && calls.returned.load(Ordering::SeqCst)
                            == calls.emitted.load(Ordering::SeqCst)
                    {
                        break Handover::Returned;
                    }
                    if Instant::now() >= deadline {
                        break Handover::Waiting;
                    }
                    std::thread::sleep(millis(1));
                };
                *hold.handover.lock().unwrap() = Some(handover);
            });
        }
    }

    #[test]
    fn stop_while_uridecodebin3_switches_to_the_successor_stops() {
        stop_while_the_successor_is_held_stops("switch-stop", false);
    }

    #[test]
    fn stop_while_the_successor_waits_for_the_input_to_drain_stops() {
        // The successor reaches uridecodebin3 before the current track has
        // drained, so uridecodebin3 would wait for the drain, which the stop
        // does not announce once it has begun.
        stop_while_the_successor_is_held_stops("switch-stop-undrained", true);
    }

    /// Stops while uridecodebin3 switches to the successor, or, when
    /// `undrained`, while the successor waits for the current track to
    /// drain.
    fn stop_while_the_successor_is_held_stops(tag: &str, undrained: bool) {
        let fixtures = Fixtures::new(tag);
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = SwitchHold::new(&engine.playbin, &b);
        if undrained {
            engine.play_until_successor_held(vec![a.clone(), b.clone()], &hold);
            assert!(!source_drained(&engine.playbin, &a));
        } else {
            engine.play_until_switch_held(vec![a.clone(), b.clone()], &hold);
        }
        hold.arm(&engine.playbin, ReleaseIn::Deactivation);
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(hold.race(), Some(SwitchRace::HeldBack));

        // Play starts the stopped track again, and its successor follows.
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    #[test]
    fn stop_while_about_to_finish_hands_over_the_successor_stops() {
        // The handover activates the successor's source, which needs the
        // state lock of uridecodebin3 that the stop holds.
        let fixtures = Fixtures::new("handover-stop");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = EndOfStreamHold::new(&engine.playbin, &a);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the end of A was not held", |_| hold.reached());
        hold.arm(&engine.playbin, &engine.trace.about_to_finish);
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(hold.handover(), Some(Handover::Returned));
        assert!(engine.prepared.is_empty(), "{:?}", engine.prepared);

        // The replayed track hands over its successor.
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    /// Plays A (4 s) until uridecodebin3 switches to B (4.5 s), with C
    /// (5 s) after it when `then_c`, and holds the switch until the next
    /// run ends. Returns the fixtures, which the tracks live as long as,
    /// the engine, the hold and the paths of B and C.
    fn hold_the_switch_to_the_successor(
        tag: &str,
        then_c: bool,
    ) -> (Fixtures, Engine, Arc<SwitchHold>, PathBuf, PathBuf) {
        let fixtures = Fixtures::new(tag);
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        let hold = SwitchHold::new(&engine.playbin, &b);
        let mut queue = vec![a, b.clone()];
        if then_c {
            queue.push(c.clone());
        }
        engine.play_until_switch_held(queue, &hold);
        hold.arm(&engine.playbin, ReleaseIn::Deactivation);
        (fixtures, engine, hold, b, c)
    }

    #[test]
    fn next_while_uridecodebin3_switches_to_the_successor_plays_the_next_track() {
        let (_fixtures, mut engine, hold, b, c) =
            hold_the_switch_to_the_successor("switch-next", true);
        engine.send(PlaybackCommand::Next);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Manual);
        engine.wait_for_playing(1, millis(4_500));
        assert_eq!(hold.race(), Some(SwitchRace::HeldBack));
        assert_change(&engine.wait_for_changes(3), &c, 2, Expect::Gapless);
    }

    #[test]
    fn seek_while_uridecodebin3_switches_to_the_successor_lands_and_plays_on() {
        let (_fixtures, mut engine, hold, b, _) =
            hold_the_switch_to_the_successor("switch-seek", false);
        // The pipeline was given B, so the seek restarts A.
        engine.send(PlaybackCommand::Seek(millis(500)));
        engine.wait_until("the seek did not land", |engine| !engine.seeked.is_empty());
        assert_eq!(hold.race(), Some(SwitchRace::HeldBack));
        assert!(engine.seeked[0].abs_diff(millis(500)) < millis(100));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    #[test]
    fn play_while_uridecodebin3_switches_to_the_successor_plays_it_gaplessly() {
        let fixtures = Fixtures::new("switch-play");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        let hold = SwitchHold::new(&engine.playbin, &b);
        engine.play_until_switch_held(vec![a, b.clone()], &hold);
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        hold.arm(&engine.playbin, ReleaseIn::Playing);
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the successor was not released", |_| hold.race().is_some());
        // Going to Playing takes neither lock that the switch holds, so the
        // switch only waits for the state change to return.
        assert_eq!(hold.race(), Some(SwitchRace::Switched));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
    }

    #[test]
    fn current_track_failing_after_a_swap_with_its_successor_plays_the_successor() {
        // A and B swap names after the pipeline opened A, so the path the
        // pipeline was given for A now names B.
        let fixtures = Fixtures::new("swap-then-fail");
        let a = fixtures.wav("a.wav", 8_000);
        let b = fixtures.wav("b.wav", 9_000);
        let mut engine = DirectEngine::start();
        let source = engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        let swap = fixtures.dir.join("swap.wav");
        std::fs::rename(&a, &swap).unwrap();
        std::fs::rename(&b, &a).unwrap();
        std::fs::rename(&swap, &b).unwrap();
        engine
            .runtime
            .apply_command(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (a.clone(), b.clone()),
                (b.clone(), a.clone()),
            ]))));
        engine.fail_reading(&source);

        let errors = engine.errors();
        assert_eq!(errors.len(), 1, "{errors:?}");
        assert_eq!(errors[0].path.as_deref(), Some(b.as_path()), "A's new name");
        assert_eq!(errors[0].outcome, PlaybackErrorOutcome::Skipped);
        // B plays under its new name, which was A's.
        engine.wait_until("row 1 did not start", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.duration.abs_diff(millis(9_000)) < millis(100)
        });
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(a.as_path())
        );
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
        assert!(engine.errors().is_empty());
    }

    #[test]
    fn renamed_current_track_failing_with_repeat_one_stops() {
        let fixtures = Fixtures::new("rename-then-fail-repeat-one");
        let a = fixtures.wav("a.wav", 8_000);
        let renamed = fixtures.dir.join("renamed a.wav");
        let mut engine = DirectEngine::start();
        let source = engine.play_until_opened(vec![a.clone()], RepeatMode::One);
        std::fs::rename(&a, &renamed).unwrap();
        engine
            .runtime
            .apply_command(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (a, renamed.clone()),
            ]))));
        engine.fail_reading(&source);

        let errors = engine.errors();
        assert_eq!(errors.len(), 1, "{errors:?}");
        assert_eq!(errors[0].path.as_deref(), Some(renamed.as_path()));
        assert_eq!(errors[0].outcome, PlaybackErrorOutcome::Stopped);
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Stopped);
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(renamed.as_path())
        );
    }

    #[test]
    fn renamed_current_track_failing_is_reported_under_its_new_name() {
        let fixtures = Fixtures::new("rename-then-fail");
        let a = fixtures.wav("a.wav", 8_000);
        let b = fixtures.wav("b.wav", 4_500);
        let renamed = fixtures.dir.join("renamed a.wav");
        let mut engine = DirectEngine::start();
        let source = engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        std::fs::rename(&a, &renamed).unwrap();
        engine
            .runtime
            .apply_command(PlaybackCommand::RemapPaths(Arc::new(PathRenames::from([
                (a, renamed.clone()),
            ]))));
        engine.fail_reading(&source);

        let errors = engine.errors();
        assert_eq!(errors.len(), 1, "{errors:?}");
        assert_eq!(errors[0].path.as_deref(), Some(renamed.as_path()));
        assert!(
            errors[0].message().contains("renamed a.wav"),
            "{}",
            errors[0].message()
        );
        assert_eq!(errors[0].outcome, PlaybackErrorOutcome::Skipped);
        engine.wait_until("row 1 did not start", |runtime| {
            runtime.snapshot.current_queue_index == Some(1)
                && runtime.snapshot.duration.abs_diff(millis(4_500)) < millis(100)
        });
        assert_eq!(
            engine.runtime.snapshot.current.as_deref(),
            Some(b.as_path())
        );
    }

    #[test]
    fn shuffle_with_repeat_all_replays_the_track_left_after_its_successors_fail() {
        // With this seed, the successor search refreshes the shuffle pool
        // and picks a failed track again before it reaches A.
        let fixtures = Fixtures::new("shuffle-failed-successors");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.corrupt("b.wav");
        let c = fixtures.corrupt("c.wav");
        let mut engine = Engine::start();
        engine.queue.lock().unwrap().seed_shuffle(2);
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::All));
        engine.send(PlaybackCommand::SetShuffle(true));
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_errors(2);
        assert_change(&engine.wait_for_changes(2), &a, 0, Expect::Automatic);
        engine.wait_for_playing(0, millis(4_000));
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);

        assert!(
            engine
                .errors
                .iter()
                .all(|error| error.outcome == PlaybackErrorOutcome::Skipped),
            "{:?}",
            engine.errors
        );
        let mut failed: Vec<_> = engine
            .errors
            .iter()
            .map(|error| error.path.clone())
            .collect();
        failed.sort();
        assert_eq!(failed, vec![Some(b), Some(c)]);
    }

    #[test]
    fn tracks_failing_in_a_row_stop_playback_with_a_message() {
        let fixtures = Fixtures::new("failures-in-a-row");
        let mut queue: Vec<_> = (0..6)
            .map(|index| fixtures.corrupt(&format!("bad {index}.wav")))
            .collect();
        queue.push(fixtures.wav("good.wav", 4_000));
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(queue.clone()));
        engine.send(PlaybackCommand::Play);
        let last = engine.wait_for_errors(5);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });

        for (index, error) in engine.errors.iter().enumerate().take(4) {
            assert_eq!(error.path.as_deref(), Some(queue[index].as_path()));
            assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
        }
        assert_eq!(last.path.as_deref(), Some(queue[4].as_path()));
        assert_eq!(last.outcome, PlaybackErrorOutcome::StoppedAfterFailures(5));
        assert!(
            last.message().contains("5 tracks in a row"),
            "{}",
            last.message()
        );
        assert_eq!(engine.snapshot.current.as_deref(), Some(queue[4].as_path()));
        assert_eq!(engine.errors.len(), 5);
        let rows: Vec<_> = engine.changes.iter().map(|change| change.index).collect();
        assert_eq!(rows, vec![0, 1, 2, 3, 4]);
    }

    #[test]
    fn queue_where_every_track_fails_stops_with_repeat_all_and_repeat_one() {
        let fixtures = Fixtures::new("all-fail");
        let queue = vec![fixtures.corrupt("bad 0.wav"), fixtures.corrupt("bad 1.wav")];
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::All));
        engine.send(PlaybackCommand::LoadQueue(queue.clone()));
        engine.send(PlaybackCommand::Play);
        let stopped = engine.wait_for_errors(2);
        assert_eq!(engine.errors[0].outcome, PlaybackErrorOutcome::Skipped);
        assert_eq!(stopped.path.as_deref(), Some(queue[1].as_path()));
        assert_eq!(stopped.outcome, PlaybackErrorOutcome::Stopped);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });

        // Repeat-one plays only the failed track, so it stops at once.
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::Play);
        let stopped = engine.wait_for_errors(3);
        assert_eq!(stopped.path.as_deref(), Some(queue[1].as_path()));
        assert_eq!(stopped.outcome, PlaybackErrorOutcome::Stopped);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert_eq!(engine.errors.len(), 3);
        assert_eq!(engine.changes.len(), 2, "{:?}", engine.changes);
    }

    /// Block the data of the next `count` streams of `file` that a
    /// `parsebin` of `playbin` exposes, at the parser, as a race in
    /// `parsebin` does (see `parsebin_stall`). Nothing lets the data go
    /// until the run ends. Returns how many streams were blocked.
    fn block_exposed_streams(
        playbin: &gst::Element,
        file: &Path,
        count: usize,
    ) -> Arc<AtomicUsize> {
        /// Increment `counter` unless it has reached `bound`; returns
        /// whether it did.
        fn count_below(counter: &AtomicUsize, bound: usize) -> bool {
            let mut counted = counter.load(Ordering::SeqCst);
            while counted < bound {
                match counter.compare_exchange_weak(
                    counted,
                    counted + 1,
                    Ordering::SeqCst,
                    Ordering::SeqCst,
                ) {
                    Ok(_) => return true,
                    Err(current) => counted = current,
                }
            }
            false
        }

        let blocked = Arc::new(AtomicUsize::new(0));
        let counted = Arc::clone(&blocked);
        let file = file.to_path_buf();
        playbin.connect("deep-element-added", false, move |values| {
            let parsebin = values.get(2)?.get::<gst::Element>().ok()?;
            if parsebin.factory()?.name() != "parsebin" {
                return None;
            }
            let (counted, file) = (Arc::clone(&counted), file.clone());
            parsebin.connect_pad_added(move |parsebin, pad| {
                if input_file(Some(parsebin.upcast_ref())).as_ref() != Some(&file)
                    || !count_below(&counted, count)
                {
                    return;
                }
                let parser = pad
                    .downcast_ref::<gst::GhostPad>()
                    .and_then(gst::prelude::GhostPadExt::target)
                    .expect("the exposed stream's parser");
                parser.add_probe(
                    gst::PadProbeType::BLOCK
                        | gst::PadProbeType::BUFFER
                        | gst::PadProbeType::BUFFER_LIST,
                    |_, _| gst::PadProbeReturn::Ok,
                );
            });
            None
        });
        blocked
    }

    #[test]
    fn current_track_that_parsebin_holds_after_exposing_it_plays_once_restarted() {
        // GStreamer 1.24 and 1.28 can block the parser of a stream again
        // after exposing the stream, so the run never prerolls.
        let fixtures = Fixtures::new("parsebin-stall");
        let a = fixtures.mp3("a.mp3", 4_800);
        let b = fixtures.mp3("b.mp3", 5_280);
        let mut engine = Engine::start();
        let blocked = block_exposed_streams(&engine.playbin, &a, 1);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_800));
        engine.wait_until("A did not play", |engine| {
            engine.snapshot.position >= millis(500)
        });
        assert_eq!(blocked.load(Ordering::SeqCst), 1);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
        assert_eq!(engine.snapshot.current.as_deref(), Some(a.as_path()));
        assert_eq!(engine.changes.len(), 1, "{:?}", engine.changes);
    }

    #[test]
    fn current_track_that_parsebin_holds_twice_fails() {
        let fixtures = Fixtures::new("parsebin-stall-twice");
        let a = fixtures.mp3("a.mp3", 4_800);
        let b = fixtures.mp3("b.mp3", 5_280);
        let mut engine = Engine::start();
        let blocked = block_exposed_streams(&engine.playbin, &a, 2);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(a.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
        assert_eq!(error.detail, STALLED_STREAM_DETAIL);
        assert_eq!(
            error.message(),
            "Couldn't play \u{201c}a.mp3\u{201d}; skipped it."
        );
        assert_eq!(
            error.reason(),
            "playback could not start: GStreamer stalled twice while opening it"
        );
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Automatic);
        engine.wait_for_playing(1, millis(5_280));
        assert_eq!(blocked.load(Ordering::SeqCst), 2);
        assert_eq!(engine.errors.len(), 1, "{:?}", engine.errors);
    }

    #[test]
    fn successor_that_parsebin_holds_after_exposing_it_follows_once_restarted() {
        // The successor's stream never reaches the output, so the pipeline
        // would stop at the end of A without an error.
        let fixtures = Fixtures::new("parsebin-stall-successor");
        let a = fixtures.mp3("a.mp3", 4_800);
        let b = fixtures.mp3("b.mp3", 5_280);
        let mut engine = Engine::start();
        let blocked = block_exposed_streams(&engine.playbin, &b, 1);
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_800));
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.wait_for_playing(1, millis(5_280));
        assert_eq!(blocked.load(Ordering::SeqCst), 1);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn failure_with_a_successor_staged_for_end_of_stream_leaves_no_stale_advance() {
        // B has another extension, so it is staged to start at the end of
        // A rather than handed to the pipeline.
        let fixtures = Fixtures::new("fail-staged");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wave", 4_500);
        let c = fixtures.wav("c.wav", 5_000);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.send(PlaybackCommand::Play);
        // The pipeline read all of A, so it asked for the successor.
        engine.wait_until("the position did not reach 3 s", |engine| {
            engine.snapshot.position >= millis(3_000)
        });
        assert_eq!(engine.snapshot.current_queue_index, Some(0));

        engine.post_shared_error(gst::StreamError::Decode, "injected decoder failure");
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(a.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Skipped);
        assert_eq!(error.detail, "injected decoder failure");
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Automatic);
        engine.wait_for_playing(1, millis(4_500));

        // Stop and Play replay B, and C follows it.
        engine.send(PlaybackCommand::Stop);
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(1, millis(4_500));
        assert_change(&engine.wait_for_changes(3), &c, 2, Expect::Automatic);
        engine.wait_for_playing(2, millis(5_000));
        assert_eq!(engine.changes.len(), 3, "{:?}", engine.changes);
    }

    #[test]
    fn missing_plugin_is_named_in_the_error() {
        let fixtures = Fixtures::new("missing-plugin");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = Engine::start();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_playing(0, millis(4_000));

        let caps = gst::Caps::builder("audio/x-flac").build();
        let missing = gst_pbutils::MissingPluginMessage::builder_for_decoder(&caps)
            .src(&engine.playbin)
            .build();
        let description = gst_pbutils::MissingPluginMessage::parse(&missing)
            .unwrap()
            .description()
            .to_string();
        assert!(!description.is_empty());
        engine.post(missing);
        engine.post_shared_error(
            gst::CoreError::MissingPlugin,
            "Your GStreamer installation is missing a plug-in.",
        );
        let error = engine.wait_for_errors(1);
        assert_eq!(error.path.as_deref(), Some(a.as_path()));
        assert_eq!(
            error.detail,
            format!("missing GStreamer plugin: {description}")
        );
        assert!(error.reason().contains(&description), "{}", error.reason());
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Automatic);
    }

    #[test]
    fn engine_that_cannot_start_reports_why_and_fails_commands() {
        fn no_output() -> anyhow::Result<Output> {
            Err(anyhow!("no audio output in this test"))
        }
        let (analysis_tx, _analysis) = unbounded();
        let (engine, events) =
            crate::playback::PlaybackEngine::spawn(|event_tx, failure, exit_tx| {
                spawn_engine_with_output(analysis_tx, event_tx, failure, exit_tx, no_output)
            });
        let unavailable = |event: Option<PlaybackEvent>| match event {
            Some(PlaybackEvent::Error(error)) => {
                assert_eq!(error.outcome, PlaybackErrorOutcome::EngineUnavailable);
                assert_eq!(error.path, None);
                assert!(
                    error.detail.contains("no audio output in this test"),
                    "{error:?}"
                );
            }
            other => panic!("expected the engine failure, got {other:?}"),
        };
        unavailable(events.recv_timeout(TIMEOUT).ok());

        engine.command(PlaybackCommand::Play);
        unavailable(events.try_recv().ok());
        engine.command(PlaybackCommand::Poll);
        // The bridge's polls are not reported, and the event channel stays
        // open, so the bridge does not spin on a closed channel.
        assert!(matches!(
            events.recv_timeout(millis(100)),
            Err(crossbeam_channel::RecvTimeoutError::Timeout)
        ));
    }

    /// The buffers of the last pipeline run among `buffers`: those from
    /// the last one at the start of a stream on.
    fn last_run(buffers: &[OutputBuffer]) -> &[OutputBuffer] {
        let start = buffers
            .iter()
            .rposition(|buffer| buffer.stream_time.is_zero())
            .expect("a run started");
        &buffers[start..]
    }

    /// Assert that `run`, the buffers of a track from where it started,
    /// fades in from silence over its first buffers.
    #[track_caller]
    fn assert_fades_in(run: &[OutputBuffer]) {
        assert!(run[0].peak < WAV_PEAK / 2.0, "{run:?}");
        let full = run
            .iter()
            .position(|buffer| buffer.peak > WAV_PEAK * 0.99)
            .unwrap_or_else(|| panic!("never at full level: {run:?}"));
        assert!(
            run[full].stream_time < run[0].stream_time + millis(300),
            "full level only at {:?}: {run:?}",
            run[full].stream_time
        );
        assert!(
            run[..=full]
                .windows(2)
                .all(|pair| pair[1].peak >= pair[0].peak),
            "the fade-in does not rise: {run:?}"
        );
        assert!(
            run[full..]
                .iter()
                .all(|buffer| buffer.peak > WAV_PEAK * 0.99),
            "{run:?}"
        );
    }

    #[test]
    fn volume_change_reaches_an_output_without_stream_volume_at_once() {
        // Playsink applies the volume itself for an output, such as this
        // fakesink, that does not control the stream volume.
        let fixtures = Fixtures::new("volume-latency");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let mut engine = Engine::start();
        let output = record_output(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.5 s", |engine| {
            engine.snapshot.position >= millis(500)
        });
        let changed_at = engine
            .playbin
            .query_position::<gst::ClockTime>()
            .map(|position| Duration::from_nanos(position.nseconds()))
            .unwrap();
        engine.send(PlaybackCommand::SetVolume(0.0));
        let silent_by = changed_at + VOLUME_FADE_FULL_SCALE + millis(300);
        engine.wait_until("the position did not pass the fade", |engine| {
            engine.snapshot.position >= silent_by + millis(100)
        });

        let buffers = output.lock().unwrap().clone();
        let full = buffers
            .iter()
            .position(|buffer| buffer.peak > WAV_PEAK * 0.99)
            .expect("full level");
        let faded = full
            + buffers[full..]
                .iter()
                .position(|buffer| buffer.peak < WAV_PEAK * 0.9)
                .expect("the fade reached the output");
        // Within two of these 43 ms buffers, rather than after the second
        // of audio a queue before the output would hold.
        assert!(
            buffers[faded].stream_time < changed_at + millis(200),
            "the volume change at {changed_at:?} reached the output at {:?}",
            buffers[faded].stream_time
        );
        let silent = buffers[faded..]
            .iter()
            .find(|buffer| buffer.peak < WAV_PEAK * 0.001)
            .map(|buffer| buffer.stream_time);
        assert!(
            silent.is_some_and(|silent| silent < silent_by),
            "silent at {silent:?}, expected by {silent_by:?}"
        );
    }

    /// Assert that `run`, the buffers of a track from its start, plays at
    /// full level from its first sample, so its own attack is heard as
    /// recorded.
    #[track_caller]
    fn assert_full_level_from_the_start(run: &[OutputBuffer]) {
        assert!(run[0].stream_time.is_zero(), "{run:?}");
        assert!(
            run.iter().all(|buffer| buffer.peak > WAV_PEAK * 0.99),
            "faded in: {run:?}"
        );
    }

    #[test]
    fn each_track_plays_from_its_start_at_full_level() {
        let fixtures = Fixtures::new("track-start");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let b = fixtures.wav_at("b.wav", 4_000, 48_000);
        let mut engine = Engine::start();
        let output = record_output(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.6 s", |engine| {
            engine.snapshot.position >= millis(600)
        });
        assert_full_level_from_the_start(last_run(&output.lock().unwrap()));

        // Next while playing.
        engine.send(PlaybackCommand::Next);
        engine.wait_until("row 1 did not reach 0.6 s", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(600)
        });
        assert_full_level_from_the_start(last_run(&output.lock().unwrap()));

        // Play after a stop, which starts the track from its start.
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("playback did not stop", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        let stopped_at = output.lock().unwrap().len();
        engine.send(PlaybackCommand::Play);
        engine.wait_until("row 1 did not play again to 0.6 s", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(600)
        });
        assert_full_level_from_the_start(last_run(&output.lock().unwrap()[stopped_at..]));
    }

    #[test]
    fn a_cued_start_within_a_track_fades_in() {
        for test_output in TestOutput::ALL {
            a_cued_start_within_a_track_fades_in_on(test_output);
        }
    }

    fn a_cued_start_within_a_track_fades_in_on(test_output: TestOutput) {
        let fixtures = Fixtures::new(&format!("cue-fade-in-{test_output:?}"));
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let (mut engine, output) = start_recording(test_output);
        // As a restored session does.
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Cue {
            position: millis(2_000),
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.wait_until("the cue did not land", |engine| {
            !engine.seeked.is_empty() && engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not reach 2.6 s", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(2_600)
        });
        let buffers = output.lock().unwrap();
        // From the buffer the cue prerolled, which the output plays first.
        let cued = buffers
            .iter()
            .position(|buffer| buffer.stream_time >= millis(1_900))
            .expect("the cue prerolled");
        let played = &buffers[cued..];
        assert!(
            played[0].stream_time.abs_diff(millis(2_000)) < millis(100),
            "{test_output:?}: {played:?}"
        );
        assert_fades_in(played);
    }

    /// Assert that `run`, rendered buffers of a track from its start, play
    /// at linear gain `gain` from the first sample on: no fade, gap or
    /// louder burst.
    #[track_caller]
    fn assert_at_gain_from_the_start(run: &[OutputBuffer], gain: f64) {
        assert!(run[0].stream_time.is_zero(), "{run:?}");
        assert_at_gain(run, gain);
    }

    /// Assert that every buffer of `buffers` plays at linear gain `gain`.
    #[track_caller]
    fn assert_at_gain(buffers: &[OutputBuffer], gain: f64) {
        assert!(!buffers.is_empty());
        let expected = WAV_PEAK * gain;
        let off: Vec<_> = buffers
            .iter()
            .filter(|buffer| (buffer.peak - expected).abs() > WAV_PEAK * 0.01)
            .collect();
        assert!(off.is_empty(), "not at {expected}: {off:?} of {buffers:?}");
    }

    /// Play the 48 kHz track `a` on an output that applies the volume
    /// until 1 s, pause it, and return the engine, its rendered buffers,
    /// and how many it had rendered when it paused.
    fn pause_mid_track_on_an_output_that_applies_the_volume(
        a: PathBuf,
    ) -> (Engine, Arc<Mutex<Vec<OutputBuffer>>>, usize) {
        let (mut engine, output) = start_recording(TestOutput::AppliesVolume);
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 1 s", |engine| {
            engine.snapshot.position >= millis(1_000)
        });
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        let paused_at = output.lock().unwrap().len();
        (engine, output, paused_at)
    }

    #[test]
    fn muting_while_paused_silences_every_sample_of_the_resume() {
        let fixtures = Fixtures::new("paused-mute");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let (mut engine, output, paused_at) =
            pause_mid_track_on_an_output_that_applies_the_volume(a);
        let resumed_from = engine.snapshot.position;
        engine.send(PlaybackCommand::SetVolume(0.0));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not resume for 0.6 s", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= resumed_from + millis(600)
        });
        let buffers = output.lock().unwrap();
        assert_at_gain(&buffers[..paused_at], 1.0);
        let resumed = &buffers[paused_at..];
        // From the buffer the paused output held on.
        assert!(
            resumed[0].stream_time <= resumed_from + millis(100),
            "{resumed:?}"
        );
        assert_at_gain(resumed, 0.0);
    }

    #[test]
    fn unmuting_while_paused_resumes_at_the_volume_without_a_gap() {
        let fixtures = Fixtures::new("paused-unmute");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let (mut engine, output) = start_recording(TestOutput::AppliesVolume);
        engine.send(PlaybackCommand::SetVolume(0.0));
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 1 s", |engine| {
            engine.snapshot.position >= millis(1_000)
        });
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        let paused_at = output.lock().unwrap().len();
        let resumed_from = engine.snapshot.position;
        engine.send(PlaybackCommand::SetVolume(0.5));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("playback did not resume for 0.6 s", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= resumed_from + millis(600)
        });
        let buffers = output.lock().unwrap();
        assert_at_gain(&buffers[..paused_at], 0.0);
        // The resume goes on from the last buffer played, at the volume.
        let last_played = buffers[paused_at - 1].stream_time;
        let resumed = &buffers[paused_at..];
        assert!(resumed[0].stream_time > last_played, "{resumed:?}");
        assert!(
            resumed[0].stream_time - last_played < millis(100),
            "a gap from {last_played:?}: {resumed:?}"
        );
        assert_at_gain(resumed, f64::from(super::super::volume_level_to_gain(0.5)));
    }

    /// How a test brings a paused pipeline to a track's start before Play.
    #[derive(Debug, Clone, Copy)]
    enum PausedStart {
        /// A cue at the start, as a restored session saved there.
        Cue,
        /// A cue at the start, then a volume change while paused there.
        CueThenVolume,
        /// A track picked while paused.
        PickedWhilePaused,
        /// A track picked while paused, and Play pressed before the output
        /// has picked its sink.
        PlayBeforeAPickedTrackPrerolls,
        /// A seek to the start while paused within a track.
        PausedSeek,
        /// Play pressed right after a seek to the start while paused within
        /// a track, before the seek lands.
        PlayBeforeTheSeekLands,
    }

    #[test]
    fn paused_starts_at_a_tracks_start_play_their_attack_at_the_volume() {
        for start in [
            PausedStart::Cue,
            PausedStart::CueThenVolume,
            PausedStart::PickedWhilePaused,
            PausedStart::PlayBeforeAPickedTrackPrerolls,
            PausedStart::PausedSeek,
            PausedStart::PlayBeforeTheSeekLands,
        ] {
            let fixtures = Fixtures::new(&format!("paused-start-{start:?}"));
            let a = fixtures.wav_at("a.wav", 4_000, 48_000);
            let b = fixtures.wav_at("b.wav", 4_000, 48_000);
            let (mut engine, output) = start_recording(TestOutput::AppliesVolume);
            let cue = |engine: &mut Engine, position| {
                engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
                engine.send(PlaybackCommand::Cue {
                    position,
                    expected: FileStamp::of(&a).expect("stamp"),
                });
                engine.wait_until("the cue did not land", |engine| {
                    !engine.seeked.is_empty() && engine.snapshot.state == PlaybackState::Paused
                });
            };
            let mut gain = 1.0;
            let mut hold = None;
            let row = match start {
                PausedStart::Cue => {
                    cue(&mut engine, Duration::ZERO);
                    0
                }
                PausedStart::CueThenVolume => {
                    cue(&mut engine, Duration::ZERO);
                    engine.send(PlaybackCommand::SetVolume(0.6));
                    gain = f64::from(super::super::volume_level_to_gain(0.6));
                    0
                }
                PausedStart::PickedWhilePaused => {
                    engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
                    engine.send(PlaybackCommand::Play);
                    engine.wait_until("the position did not reach 0.5 s", |engine| {
                        engine.snapshot.position >= millis(500)
                    });
                    engine.send(PlaybackCommand::Pause);
                    engine.send(PlaybackCommand::PlayAt(1));
                    engine.wait_until("row 1 was not picked", |engine| {
                        engine.snapshot.current_queue_index == Some(1)
                            && engine.snapshot.state == PlaybackState::Paused
                    });
                    1
                }
                PausedStart::PlayBeforeAPickedTrackPrerolls => {
                    engine.send(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
                    engine.send(PlaybackCommand::Play);
                    engine.wait_until("the position did not reach 0.5 s", |engine| {
                        engine.snapshot.position >= millis(500)
                    });
                    engine.send(PlaybackCommand::Pause);
                    let held = hold_reads(&b);
                    engine.send(PlaybackCommand::PlayAt(1));
                    engine.wait_until("no read of row 1 was held", |_| held.holds_a_read());
                    hold = Some(held);
                    1
                }
                PausedStart::PausedSeek => {
                    cue(&mut engine, millis(2_000));
                    engine.send(PlaybackCommand::Seek(Duration::ZERO));
                    engine.wait_until("the seek did not land", |engine| {
                        engine.snapshot.seek_landed_serial == 1
                    });
                    0
                }
                PausedStart::PlayBeforeTheSeekLands => {
                    cue(&mut engine, millis(2_000));
                    engine.send(PlaybackCommand::Seek(Duration::ZERO));
                    0
                }
            };
            let played_before = output.lock().unwrap().len();
            engine.send(PlaybackCommand::Play);
            if let Some(hold) = hold {
                engine.wait_until("Play was not taken", |engine| {
                    engine.snapshot.state == PlaybackState::Playing
                });
                // Play again, as a second request over MPRIS does, before
                // the run has prerolled.
                let snapshots = engine.snapshots.len();
                engine.send(PlaybackCommand::Play);
                engine.wait_until("the second Play was not taken", |engine| {
                    engine.snapshots.len() > snapshots
                });
                hold.release();
            }
            engine.wait_until("the track did not play to 0.6 s", |engine| {
                engine.snapshot.state == PlaybackState::Playing
                    && engine.snapshot.current_queue_index == Some(row)
                    && engine.snapshot.seek_serial == engine.snapshot.seek_landed_serial
                    && engine.snapshot.position >= millis(600)
            });
            let buffers = output.lock().unwrap();
            let played = &buffers[played_before..];
            assert!(!played.is_empty(), "{start:?}");
            // The first buffer played is the one the pipeline held.
            assert!(played[0].stream_time.is_zero(), "{start:?}: {played:?}");
            assert_at_gain_from_the_start(played, gain);
        }
    }

    test_on_each_output!(
        a_restart_for_a_seek_fades_in_from_a_silent_preroll,
        a_restart_for_a_seek_fades_in_from_a_silent_preroll_on
    );

    /// The seek reaches the successor that the pipeline was handed, so the
    /// run restarts for it. Its preroll mid-track is silent, and the run
    /// fades in from there, rather than playing a buffer at the gain a fade
    /// reached while it prerolled, then dropping to silence.
    fn a_restart_for_a_seek_fades_in_from_a_silent_preroll_on(test_output: TestOutput) {
        let fixtures = Fixtures::new(&format!("restart-preroll-{test_output:?}"));
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let b = fixtures.wav_at("b.wav", 4_000, 48_000);
        let (mut engine, output) = start_recording(test_output);
        engine.send(PlaybackCommand::SetVolume(0.7));
        engine.send(PlaybackCommand::LoadQueue(vec![a, b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the successor was not handed over by 3 s", |engine| {
            engine.queue.lock().unwrap().successor_handed_to_pipeline()
                && engine.snapshot.position >= millis(3_000)
        });
        let seeked_at = output.lock().unwrap().len();
        engine.send(PlaybackCommand::Seek(millis(1_000)));
        engine.wait_until("the restarted run did not play to 1.6 s", |engine| {
            engine.snapshot.seek_landed_serial == 1
                && engine.snapshot.current_queue_index == Some(0)
                && engine.snapshot.position >= millis(1_600)
        });
        let buffers = output.lock().unwrap();
        // The restarted run prerolls at its start before it takes the
        // seek, and the output sees that buffer before the flush.
        let restarted = seeked_at
            + buffers[seeked_at..]
                .iter()
                .position(|buffer| (millis(900)..millis(2_000)).contains(&buffer.stream_time))
                .expect("the restarted run played");
        let run = &buffers[restarted..];
        assert!(
            run[0].stream_time.abs_diff(millis(1_000)) < millis(100),
            "{test_output:?}: {run:?}"
        );
        assert!(run[0].peak < WAV_PEAK * 1e-3, "{test_output:?}: {run:?}");
        let gain = f64::from(super::super::volume_level_to_gain(0.7));
        let full = run
            .iter()
            .position(|buffer| buffer.peak > WAV_PEAK * gain * 0.99)
            .unwrap_or_else(|| panic!("{test_output:?}: never at the volume: {run:?}"));
        assert!(
            run[..=full]
                .windows(2)
                .all(|pair| pair[1].peak >= pair[0].peak),
            "{test_output:?}: the fade-in does not rise: {run:?}"
        );
    }

    #[test]
    fn play_after_the_queue_ended_plays_from_the_start_at_full_level() {
        let fixtures = Fixtures::new("ended-start");
        let a = fixtures.wav_at("a.wav", 1_000, 48_000);
        let mut engine = Engine::start();
        let output = record_output(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the track did not play", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(300)
        });
        engine.wait_until("the queue did not end", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        let ended_at = output.lock().unwrap().len();
        assert!(ended_at > 0, "nothing played");
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the track did not play again to 0.6 s", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(600)
        });
        assert_full_level_from_the_start(last_run(&output.lock().unwrap()[ended_at..]));
    }

    /// Assert that `switches`, the buffers of the tracks that played
    /// gaplessly, stay at full level from the end of the first track's
    /// fade-in on.
    #[track_caller]
    fn assert_full_level_across_switches(buffers: &[OutputBuffer]) {
        let full = buffers
            .iter()
            .position(|buffer| buffer.peak > WAV_PEAK * 0.99)
            .expect("full level");
        let quieter: Vec<_> = buffers[full..]
            .iter()
            .filter(|buffer| buffer.peak <= WAV_PEAK * 0.99)
            .collect();
        assert!(quieter.is_empty(), "quieter buffers: {quieter:?}");
        // The output played into the next track.
        assert!(
            buffers[full..]
                .windows(2)
                .any(|pair| pair[1].stream_time < pair[0].stream_time),
            "{buffers:?}"
        );
    }

    #[test]
    fn no_damaged_ac3_frame_reaches_a_decoder_across_a_gapless_switch() {
        let fixtures = Fixtures::new("damaged-ac3");
        let a = fixtures.damaged_ac3("a.ac3");
        let b = fixtures.damaged_ac3("b.ac3");
        let mut engine = Engine::start();
        let frames = record_decoder_input(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.wait_until("row 1 did not reach its damaged frame", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(1_100)
        });
        let frames = frames.lock().unwrap();
        // All of the first track and the second one's first damaged frame.
        assert!(frames.len() > 4 * TEST_AC3_FRAMES + SEAMED_FRAME);
        for frame in frames.iter() {
            assert!(!ac3_frame_is_damaged(&frame.bytes), "{:?}", frame.pts);
        }
    }

    /// The peak of `TEST_AC3`'s tone, which its dynamic range words would
    /// turn down to a quarter.
    const AC3_TONE_PEAK: f64 = 0.125;

    /// The loudest of `buffers` within `times` of their stream.
    fn loudest_within(buffers: &[OutputBuffer], times: std::ops::Range<Duration>) -> f64 {
        buffers
            .iter()
            .filter(|buffer| times.contains(&buffer.stream_time))
            .fold(0.0, |loudest, buffer| loudest.max(buffer.peak))
    }

    #[track_caller]
    fn assert_full_ac3_level(what: &str, peak: f64) {
        assert!(
            (peak - AC3_TONE_PEAK).abs() < 0.01,
            "{what}: the tone peaks at {peak}, not {AC3_TONE_PEAK}"
        );
    }

    #[test]
    fn ac3_plays_at_its_full_dynamic_range_from_the_start_and_after_a_seek() {
        let fixtures = Fixtures::new("ac3-dynamic-range");
        let track = fixtures.compressed_ac3("compressed.ac3", 4);
        let (mut engine, output) = start_recording(TestOutput::Fake);
        engine.send(PlaybackCommand::LoadQueue(vec![track]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 1.5 s", |engine| {
            engine.snapshot.position >= millis(1_500)
        });
        let from_start = loudest_within(&output.lock().unwrap(), millis(500)..millis(1_400));
        assert_full_ac3_level("from the start", from_start);

        let before_seek = output.lock().unwrap().len();
        engine.send(PlaybackCommand::Seek(millis(2_500)));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 1
        });
        engine.wait_until("the position did not reach 3.5 s", |engine| {
            engine.snapshot.position >= millis(3_500)
        });
        let after_seek = loudest_within(
            &output.lock().unwrap()[before_seek..],
            millis(2_700)..millis(3_400),
        );
        assert_full_ac3_level("after a seek", after_seek);
    }

    #[test]
    fn ac3_plays_at_its_full_dynamic_range_after_a_gapless_switch_into_it() {
        let fixtures = Fixtures::new("ac3-dynamic-range-gapless");
        let a = fixtures.compressed_ac3("a.ac3", 2);
        let b = fixtures.compressed_ac3("b.ac3", 2);
        let (mut engine, output) = start_recording(TestOutput::Fake);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.wait_until("row 1 did not reach 1.5 s", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(1_500)
        });
        let buffers = output.lock().unwrap().clone();
        // The second track's buffers start where the stream time goes back.
        let switch = buffers
            .windows(2)
            .position(|pair| pair[1].stream_time < pair[0].stream_time)
            .expect("the output played into the second track")
            + 1;
        assert_full_ac3_level(
            "the first track",
            loudest_within(&buffers[..switch], millis(500)..millis(1_900)),
        );
        assert_full_ac3_level(
            "the second track",
            loudest_within(&buffers[switch..], millis(200)..millis(1_400)),
        );
    }

    #[test]
    fn seek_in_raw_ac3_reads_from_the_second_before_its_target_with_exact_frame_times() {
        // 150 repeats of the 1.024 s tone, after a partial frame and before
        // a tag, which the parser does not see.
        let fixtures = Fixtures::new("ac3-index");
        let stream = crate::raw_audio::TEST_AC3.repeat(150);
        let (bytes, audio) = crate::raw_audio::ripped_surround_bytes(&stream);
        let track = fixtures.dir.join("long.ac3");
        std::fs::write(&track, &bytes).unwrap();
        let mut engine = Engine::start();
        let received = count_received_bytes(&engine.playbin, "ac3parse");
        let frames = record_decoder_input(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![track.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.5 s", |engine| {
            engine.snapshot.position >= millis(500)
        });
        crate::raw_audio::wait_until_indexed(&track);

        let target = Duration::from_micros(120_010_500);
        let read_before = received.load(Ordering::Relaxed);
        let frames_before = frames.lock().unwrap().len();
        engine.send(PlaybackCommand::Seek(target));
        engine.wait_until("the seek did not land", |engine| {
            engine.snapshot.seek_landed_serial == 1
        });
        let read = received.load(Ordering::Relaxed) - read_before;
        let up_to_target = (audio.len() as u64) * 120 / 154;
        assert!(
            read < up_to_target / 4,
            "the seek read {read} bytes; the file holds {up_to_target} up to the target"
        );
        assert_eq!(engine.seeked.len(), 1, "{:?}", engine.seeked);
        assert!(
            engine.seeked[0].abs_diff(target) < millis(50),
            "landed at {:?}",
            engine.seeked
        );

        // The frames after the seek start from the index entry before the
        // target, and each is stamped with the time of its place in the
        // stream, so the decoder cuts the audio before the target to the
        // sample.
        let frame_len = crate::raw_audio::TEST_AC3.len() / TEST_AC3_FRAMES;
        let frame_nanos = 32_000_000;
        let target_frame = u64::try_from(target.as_nanos()).unwrap() / frame_nanos;
        engine.wait_until("the frame of the target did not reach the decoder", |_| {
            frames.lock().unwrap()[frames_before..].iter().any(|frame| {
                frame
                    .pts
                    .is_some_and(|pts| pts.nseconds() / frame_nanos >= target_frame)
            })
        });
        let frames = frames.lock().unwrap()[frames_before..].to_vec();
        let first = frames[0].pts.expect("time stamp").nseconds();
        assert!(
            first <= target_frame * frame_nanos
                && first + 1_100_000_000 > target_frame * frame_nanos,
            "decoding started at {first} ns"
        );
        for frame in &frames {
            let pts = frame.pts.expect("time stamp").nseconds();
            assert_eq!(pts % frame_nanos, 0, "{pts}");
            let in_tone = usize::try_from(pts / frame_nanos).unwrap() % TEST_AC3_FRAMES;
            assert_eq!(
                frame.bytes,
                crate::raw_audio::TEST_AC3[in_tone * frame_len..(in_tone + 1) * frame_len],
                "the frame stamped {pts} ns is not the one at that place in the stream"
            );
        }
    }

    test_on_each_output!(
        gapless_switch_plays_at_full_level,
        gapless_switch_plays_at_full_level_on
    );

    fn gapless_switch_plays_at_full_level_on(test_output: TestOutput) {
        let fixtures = Fixtures::new(&format!("gapless-level-{test_output:?}"));
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let b = fixtures.wav_at("b.wav", 4_500, 48_000);
        let (mut engine, output) = start_recording(test_output);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &b, 1, Expect::Gapless);
        engine.wait_until("row 1 did not reach 0.5 s", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(500)
        });
        assert_full_level_across_switches(&output.lock().unwrap());
    }

    test_on_each_output!(
        repeat_one_replay_plays_at_full_level,
        repeat_one_replay_plays_at_full_level_on
    );

    fn repeat_one_replay_plays_at_full_level_on(test_output: TestOutput) {
        let fixtures = Fixtures::new(&format!("repeat-one-level-{test_output:?}"));
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let (mut engine, output) = start_recording(test_output);
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Play);
        assert_change(&engine.wait_for_changes(2), &a, 0, Expect::Gapless);
        engine.wait_until("the replay did not reach 0.5 s", |engine| {
            engine.snapshot.track_token == engine.changes[1].token
                && engine.snapshot.position >= millis(500)
        });
        assert_full_level_across_switches(&output.lock().unwrap());
    }

    impl DirectEngine {
        /// Handle bus messages until the pipeline has confirmed that it
        /// plays.
        #[track_caller]
        fn wait_until_confirmed_playing(&mut self) {
            self.wait_until("the pipeline did not play", |runtime| {
                runtime.playing_state_requested_at.is_none()
            });
        }

        /// Run the fade in progress to its end, as the engine loop would.
        fn finish_fade(&mut self) {
            self.wait_until_confirmed_playing();
            let now = Instant::now();
            self.runtime.poll_volume_ramp(now);
            self.runtime.poll_volume_ramp(now + Duration::from_secs(1));
            assert!(!self.runtime.volume_ramp_pending());
        }

        /// Step a fade to `level` partway, and return when it stepped last.
        fn start_fade_to(&mut self, level: f32) -> Instant {
            self.runtime
                .apply_command(PlaybackCommand::SetVolume(level));
            let now = Instant::now();
            self.runtime.poll_volume_ramp(now);
            self.runtime.poll_volume_ramp(now + millis(20));
            assert!(self.runtime.volume_ramp_pending());
            assert!(self.runtime.volume_ramp_tick_at.is_some());
            now + millis(20)
        }

        /// Assert that a track that starts from its start plays at once at
        /// volume level `level`, without a fade or hold for the engine to
        /// step.
        #[track_caller]
        fn assert_plays_at_once_at(&mut self, level: f32) {
            let gain = super::super::volume_level_to_gain(level);
            assert!(!self.runtime.startup_gain_ramp());
            assert_eq!(self.runtime.startup_ramp_hold_left, None);
            assert!(
                (self.runtime.applied_volume - gain).abs() < f32::EPSILON,
                "applied {} rather than {gain}",
                self.runtime.applied_volume
            );
            assert!(
                (self.runtime.playbin.property::<f64>("volume") - f64::from(gain)).abs() < 1e-6
            );
            assert!(!self.runtime.volume_ramp_pending());
            self.wait_until_confirmed_playing();
            assert!(!self.runtime.volume_ramp_pending());
            assert_ne!(
                self.runtime.command_wait_timeout(Instant::now()),
                Some(VOLUME_RAMP_TICK)
            );
            assert!(
                (self.runtime.applied_volume - gain).abs() < f32::EPSILON,
                "applied {} rather than {gain} once playing",
                self.runtime.applied_volume
            );
        }

        /// Assert that the fade-in of a start, to volume level 0.5 or
        /// higher, starts from silence, however long ago a fade stepped
        /// last.
        #[track_caller]
        fn assert_fades_in_from_silence(&mut self) {
            assert!(self.runtime.startup_gain_ramp());
            self.wait_until_confirmed_playing();
            let later = Instant::now() + Duration::from_secs(2);
            self.runtime.poll_volume_ramp(later);
            assert!(self.runtime.applied_volume.abs() < f32::EPSILON);
            assert!(self.runtime.playbin.property::<f64>("volume").abs() < f64::EPSILON);
            // A third of the way: 30 ms of the 90 ms startup fade.
            self.runtime.poll_volume_ramp(later + millis(30));
            let level = super::super::volume_gain_to_level(self.runtime.applied_volume);
            assert!((level - 1.0 / 3.0).abs() < 1e-3, "level {level}");
        }
    }

    #[test]
    fn quick_switches_during_a_fade_play_at_once_at_the_volume() {
        let fixtures = Fixtures::new("switch-fade");
        let queue: Vec<_> = ["a.wav", "b.wav", "c.wav"]
            .into_iter()
            .map(|name| fixtures.wav(name, 4_000))
            .collect();
        let mut engine = DirectEngine::start();
        engine.play_until_opened(queue, RepeatMode::Off);
        engine.finish_fade();

        // Next during a volume change: the track switched to plays from
        // its start at the volume the change goes to.
        engine.start_fade_to(0.5);
        engine.runtime.apply_command(PlaybackCommand::Next);
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(1));
        engine.assert_plays_at_once_at(0.5);

        // Previous during another volume change.
        engine.start_fade_to(0.8);
        engine.runtime.apply_command(PlaybackCommand::Previous);
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(0));
        engine.assert_plays_at_once_at(0.8);
    }

    #[test]
    fn play_after_the_queue_ended_during_a_fade_plays_at_once_at_the_volume() {
        let fixtures = Fixtures::new("end-fade");
        let a = fixtures.wav("a.wav", 1_000);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        engine.start_fade_to(0.5);
        let eos = engine.handle_messages_until("end of stream", |message| {
            matches!(message.view(), gst::MessageView::Eos(_))
        });
        engine.runtime.handle_bus_message(&eos);
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Stopped);

        // Play in the same burst as the end of stream, before a fade step.
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_plays_at_once_at(0.5);
    }

    #[test]
    fn paused_starts_fade_in_from_silence_when_playsink_applies_the_volume() {
        // A paused pipeline holds a buffer prerolled while the output was
        // silent. With the volume applied before an output that does not
        // apply it itself, a later volume change does not reach that
        // buffer, so these starts fade in from silence.
        let fixtures = Fixtures::new("paused-starts");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);

        // A cue at the track's start, as a restored session saved there.
        let mut engine = DirectEngine::start();
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.runtime.apply_command(PlaybackCommand::Cue {
            position: Duration::ZERO,
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.wait_until("the cue did not land", |runtime| runtime.restart.is_none());
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Paused);
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_fades_in_from_silence();

        // A track picked while paused.
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a, b], RepeatMode::Off);
        engine.finish_fade();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        engine.runtime.apply_command(PlaybackCommand::PlayAt(1));
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Paused);
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(1));
        engine.wait_until("row 1 did not preroll", |runtime| {
            runtime.pipeline_prerolled()
        });
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_fades_in_from_silence();
    }

    impl DirectEngine {
        /// Assert that the output stays silent, however long the engine
        /// steps fades: no fade raises it, and the engine does not wake to
        /// step one.
        #[track_caller]
        fn assert_output_held_silent(&mut self) {
            assert!(!self.runtime.volume_ramp_pending());
            assert_ne!(
                self.runtime.command_wait_timeout(Instant::now()),
                Some(VOLUME_RAMP_TICK)
            );
            let now = Instant::now();
            self.runtime.poll_volume_ramp(now);
            self.runtime.poll_volume_ramp(now + Duration::from_secs(1));
            assert!(self.runtime.applied_volume.abs() < f32::EPSILON);
            assert!(self.runtime.playbin.property::<f64>("volume").abs() < f64::EPSILON);
        }

        /// Cue the first of `queue` at `position`, as a restored session
        /// does, and wait until the cue has landed.
        fn cue_and_wait(&mut self, queue: Vec<PathBuf>, position: Duration) {
            let first = queue[0].clone();
            self.runtime
                .apply_command(PlaybackCommand::LoadQueue(queue));
            self.runtime.apply_command(PlaybackCommand::Cue {
                position,
                expected: FileStamp::of(&first).expect("stamp"),
            });
            self.wait_until("the cue did not land", |runtime| runtime.restart.is_none());
            assert_eq!(self.runtime.snapshot.state, PlaybackState::Paused);
        }
    }

    #[test]
    fn playsink_gives_the_volume_to_an_output_that_applies_it() {
        for test_output in TestOutput::ALL {
            let fixtures = Fixtures::new(&format!("volume-owner-{test_output:?}"));
            let a = fixtures.wav("a.wav", 4_000);
            let mut engine = DirectEngine::start_with_output(test_output.build());
            engine.cue_and_wait(vec![a], millis(1_000));
            let applies = test_output == TestOutput::AppliesVolume;
            assert_eq!(engine.runtime.output_applies_volume(), Some(applies));
            // Playsink adds a volume element before the output only for
            // an output that does not apply the volume itself.
            let volume_element = engine
                .runtime
                .playbin
                .downcast_ref::<gst::Bin>()
                .unwrap()
                .iterate_recurse()
                .into_iter()
                .filter_map(Result::ok)
                .any(|element| {
                    element
                        .factory()
                        .is_some_and(|factory| factory.name() == "volume")
                });
            assert_eq!(volume_element, !applies, "{test_output:?}");
        }
    }

    #[test]
    fn a_volume_change_while_paused_waits_for_playback_when_playsink_applies_it() {
        // The volume element before the output does not reach the buffer
        // the paused output holds, so the change waits, and the output
        // fades to it as playback resumes.
        let fixtures = Fixtures::new("paused-volume-waits");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start();
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.0));
        assert!((engine.runtime.applied_volume - 1.0).abs() < f32::EPSILON);
        engine.runtime.apply_command(PlaybackCommand::Play);
        assert!(engine.runtime.startup_gain_ramp());
        engine.wait_until_confirmed_playing();
        let now = Instant::now();
        engine.runtime.poll_volume_ramp(now);
        engine
            .runtime
            .poll_volume_ramp(now + Duration::from_secs(1));
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
    }

    #[test]
    fn a_volume_change_while_paused_applies_at_once_to_an_output_that_applies_it() {
        let fixtures = Fixtures::new("paused-volume-at-once");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        // Muted while paused, playback resumes muted.
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.0));
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
        assert!(engine.runtime.playbin.property::<f64>("volume").abs() < f64::EPSILON);
        assert!(!engine.runtime.volume_ramp_pending());
        // Unmuted again, it resumes at the volume, without a fade.
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.5));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_plays_at_once_at(0.5);
    }

    #[test]
    fn paused_starts_at_a_tracks_start_play_at_once_on_an_output_that_applies_the_volume() {
        let fixtures = Fixtures::new("paused-starts-at-once");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);

        // A cue at the track's start, and a volume change while paused
        // there.
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.cue_and_wait(vec![a.clone(), b.clone()], Duration::ZERO);
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.8));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_plays_at_once_at(0.8);

        // A track picked while paused.
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.play_until_opened(vec![a.clone(), b.clone()], RepeatMode::Off);
        engine.finish_fade();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        engine.runtime.apply_command(PlaybackCommand::PlayAt(1));
        assert_eq!(engine.runtime.snapshot.current_queue_index, Some(1));
        engine.wait_until("row 1 did not preroll", |runtime| {
            runtime.pipeline_prerolled()
        });
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_plays_at_once_at(1.0);

        // A paused seek to the start, and Play before it lands.
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.cue_and_wait(vec![a.clone(), b.clone()], millis(2_000));
        engine
            .runtime
            .apply_command(PlaybackCommand::Seek(Duration::ZERO));
        assert!(engine.runtime.seek_pending());
        engine.runtime.apply_command(PlaybackCommand::Play);
        // The seek can restart the run, which was handed the successor.
        engine.wait_until("the seek did not land", |runtime| {
            !runtime.seek_pending() && runtime.restart.is_none()
        });
        engine.assert_plays_at_once_at(1.0);

        // Play before a cue at the start has landed: the restarted run
        // plays at once.
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.runtime.apply_command(PlaybackCommand::Cue {
            position: Duration::ZERO,
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.runtime.apply_command(PlaybackCommand::Play);
        assert!(engine.runtime.restarting());
        engine.wait_until("the cue did not land", |runtime| runtime.restart.is_none());
        engine.assert_plays_at_once_at(1.0);
    }

    /// The echo of `echo_stream_changes` tells of a sink only once it has
    /// opened its stream, as pulsesink does (#610).
    #[test]
    fn the_stream_echo_leaves_a_sink_that_has_not_opened_its_stream_alone() {
        gst::init().unwrap();
        let pipeline = gst::Pipeline::new();
        echo_stream_changes_of(pipeline.upcast_ref());
        let source = gst::ElementFactory::make("audiotestsrc").build().unwrap();
        let sink = || {
            gst::ElementFactory::make("fakeaudiosink")
                .build()
                .expect("fakeaudiosink, from gst-plugins-bad")
        };
        let (opened, unopened) = (sink(), sink());
        pipeline.add_many([&source, &opened, &unopened]).unwrap();
        source.link(&opened).unwrap();
        // Set up, as playsink has a new sink while it gives it the volume
        // and the mute, but with no stream yet.
        unopened.set_locked_state(true);
        unopened.set_state(gst::State::Ready).unwrap();
        let (echoed_tx, echoed) = unbounded();
        for sink in [&opened, &unopened] {
            let echoed_tx = echoed_tx.clone();
            sink.connect("notify::mute", false, move |values| {
                if std::thread::current().name() == Some(STREAM_ECHO_THREAD) {
                    let sink = values.first()?.get::<gst::Element>().ok()?;
                    let _ = echoed_tx.send(sink);
                }
                None
            });
        }
        pipeline.set_state(gst::State::Paused).unwrap();
        let (changed, _, _) = pipeline.state(gst::ClockTime::from_seconds(10));
        changed.unwrap();
        assert_eq!(opened.current_state(), gst::State::Paused);
        assert_eq!(unopened.current_state(), gst::State::Ready);

        unopened.set_property("volume", 0.5_f64);
        opened.set_property("volume", 0.5_f64);
        // The echo takes the changes in their order: one of the sink
        // without a stream would come first.
        let first = echoed
            .recv_timeout(Duration::from_secs(10))
            .expect("the change of the sink with a stream was not echoed");
        assert_eq!(first, opened);
        pipeline.set_state(gst::State::Null).unwrap();
        unopened.set_state(gst::State::Null).unwrap();
    }

    #[test]
    fn a_volume_set_on_the_stream_elsewhere_becomes_the_users_volume_and_stays() {
        let fixtures = Fixtures::new("outside-volume");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let b = fixtures.wav_at("b.wav", 4_000, 48_000);
        let mut engine = Engine::start_with_output(volume_applying_output);
        echo_stream_changes(&engine.playbin);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.5 s", |engine| {
            engine.snapshot.position >= millis(500)
        });
        // 66 % on Plasma's per-app slider reads as 66 %.
        let gain = server_gain(0.66);
        let sink = stream_sink(&engine.playbin);
        change_stream_elsewhere(&sink, |sink| sink.set_property("volume", gain));
        engine.wait_until("the volume set elsewhere was not taken", |engine| {
            engine.snapshot.volume < 1.0
        });
        assert_eq!(engine.outside_volumes, [0.66]);
        assert_eq!(engine.snapshot.volume, 0.66);
        // The stream plays on at it: no fade takes it back.
        engine.wait_until("the position did not reach 1 s", |engine| {
            engine.snapshot.position >= millis(1_000)
        });
        assert!((sink.property::<f64>("volume") - gain).abs() < 1e-12);

        // A restart, for a seek that reaches the successor handed over,
        // plays to a new sink, at the volume set elsewhere.
        engine.wait_until("the successor was not handed over by 3 s", |engine| {
            engine.queue.lock().unwrap().successor_handed_to_pipeline()
                && engine.snapshot.position >= millis(3_000)
        });
        engine.send(PlaybackCommand::Seek(millis(1_000)));
        engine.wait_until("the restarted run did not play to 1.6 s", |engine| {
            engine.snapshot.seek_landed_serial == 1
                && engine.snapshot.current_queue_index == Some(0)
                && engine.snapshot.position >= millis(1_600)
        });
        let restarted = stream_sink(&engine.playbin);
        assert_ne!(restarted, sink, "the run was not restarted");
        let level_gain = f64::from(super::super::volume_level_to_gain(0.66));
        assert!((restarted.property::<f64>("volume") - level_gain).abs() < 1e-6);

        // So does a track change.
        engine.send(PlaybackCommand::Next);
        engine.wait_until("the next track did not play to 0.5 s", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(500)
        });
        let next = stream_sink(&engine.playbin);
        assert_ne!(next, restarted);
        assert!((next.property::<f64>("volume") - level_gain).abs() < 1e-6);
        assert_eq!(engine.snapshot.volume, 0.66);
        assert_eq!(engine.outside_volumes, [0.66]);
    }

    #[test]
    fn a_mute_set_on_the_stream_elsewhere_shows_as_volume_0_and_keeps_the_volume() {
        let fixtures = Fixtures::new("outside-mute");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let b = fixtures.wav_at("b.wav", 4_000, 48_000);
        let mut engine = Engine::start_with_output(volume_applying_output);
        echo_stream_changes(&engine.playbin);
        let gain = |level: f32| f64::from(super::super::volume_level_to_gain(level));
        engine.send(PlaybackCommand::SetVolume(0.8));
        engine.send(PlaybackCommand::LoadQueue(vec![a, b]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.5 s", |engine| {
            engine.snapshot.position >= millis(500)
        });
        let sink = stream_sink(&engine.playbin);
        change_stream_elsewhere(&sink, |sink| sink.set_property("mute", true));
        engine.wait_until("the mute set elsewhere was not taken", |engine| {
            engine.snapshot.volume == 0.0
        });
        assert_eq!(engine.outside_volumes, [0.0]);
        assert!(sink.property::<bool>("mute"));
        assert!((sink.property::<f64>("volume") - gain(0.8)).abs() < 1e-6);

        // The next track's stream stays muted, at the volume.
        engine.send(PlaybackCommand::Next);
        engine.wait_until("the next track did not play to 0.5 s", |engine| {
            engine.snapshot.current_queue_index == Some(1)
                && engine.snapshot.position >= millis(500)
        });
        let sink = stream_sink(&engine.playbin);
        assert!(sink.property::<bool>("mute"));
        assert!((sink.property::<f64>("volume") - gain(0.8)).abs() < 1e-6);
        assert_eq!(engine.snapshot.volume, 0.0);

        // Unmuted elsewhere, the volume comes back.
        change_stream_elsewhere(&sink, |sink| sink.set_property("mute", false));
        engine.wait_until("the unmute set elsewhere was not taken", |engine| {
            engine.snapshot.volume > 0.0
        });
        assert_eq!(engine.snapshot.volume, 0.8);

        // A volume set in the app unmutes the stream.
        change_stream_elsewhere(&sink, |sink| sink.set_property("mute", true));
        engine.wait_until("the mute set elsewhere was not taken", |engine| {
            engine.snapshot.volume == 0.0
        });
        engine.send(PlaybackCommand::SetVolume(0.4));
        engine.wait_until("the output did not reach the volume set", |engine| {
            engine.snapshot.volume == 0.4
                && (sink.property::<f64>("volume") - gain(0.4)).abs() < 1e-6
        });
        assert!(!sink.property::<bool>("mute"));
        assert_eq!(engine.outside_volumes, [0.0, 0.8, 0.0]);
    }

    #[test]
    fn the_engines_own_volume_changes_are_never_taken_for_changes_made_elsewhere() {
        // Fades, the silence of new runs and restarts, gapless and
        // Repeat-One switches, with every change notified again later as
        // pulsesink does.
        let fixtures = Fixtures::new("own-volume-changes");
        let a = fixtures.wav_at("a.wav", 2_000, 48_000);
        let b = fixtures.wav_at("b.wav", 2_000, 48_000);
        let c = fixtures.wav_at("c.wav", 2_000, 48_000);
        let mut engine = Engine::start_with_output(volume_applying_output);
        echo_stream_changes(&engine.playbin);
        engine.send(PlaybackCommand::SetVolume(0.8));
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the position did not reach 0.3 s", |engine| {
            engine.snapshot.position >= millis(300)
        });
        // A fade while playing.
        engine.send(PlaybackCommand::SetVolume(0.3));
        engine.wait_until("the position did not reach 0.7 s", |engine| {
            engine.snapshot.position >= millis(700)
        });
        // Volume changes while paused, and the resume.
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("playback did not pause", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::SetVolume(0.0));
        engine.send(PlaybackCommand::SetVolume(0.6));
        engine.send(PlaybackCommand::Play);
        // A seek, then the gapless switch to b, and its Repeat-One replay.
        engine.send(PlaybackCommand::Seek(millis(1_200)));
        engine.wait_until("b did not start", |engine| {
            engine.snapshot.current_queue_index == Some(1)
        });
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
        engine.wait_until("b did not play again", |engine| {
            engine
                .changes
                .iter()
                .filter(|change| change.path == b)
                .count()
                >= 2
        });
        engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::Off));
        // A track change, and a stop and start.
        engine.send(PlaybackCommand::Next);
        engine.wait_until("c did not play to 0.3 s", |engine| {
            engine.snapshot.current_queue_index == Some(2)
                && engine.snapshot.position >= millis(300)
        });
        engine.send(PlaybackCommand::Stop);
        engine.send(PlaybackCommand::Play);
        engine.wait_until("c did not play to 0.5 s again", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(500)
        });
        assert!(
            engine.outside_volumes.is_empty(),
            "{:?}",
            engine.outside_volumes
        );
        assert_eq!(engine.snapshot.volume, 0.6);
        let gain = f64::from(super::super::volume_level_to_gain(0.6));
        assert!((stream_sink(&engine.playbin).property::<f64>("volume") - gain).abs() < 1e-6);
    }

    /// Have `sink` tell of its stream again, as pulsesink does from its
    /// streaming thread as it plays once the server has told it of a
    /// change.
    fn renotify_stream(sink: &gst::Element) {
        change_stream_elsewhere(sink, |sink| sink.notify("volume"));
    }

    #[test]
    fn a_volume_set_elsewhere_to_one_the_app_set_while_paused_is_taken() {
        // At 80 %, muted in the app while paused and set back to 80 %, with
        // the stream read only before the pause and after the resume.
        let fixtures = Fixtures::new("outside-volume-repeated");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.8));
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        let sink = stream_sink(&engine.runtime.playbin);
        renotify_stream(&sink);
        engine.runtime.handle_stream_volume_reports();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.0));
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.8));
        engine.runtime.apply_command(PlaybackCommand::Play);
        renotify_stream(&sink);
        engine.runtime.handle_stream_volume_reports();
        assert_eq!(engine.runtime.snapshot.volume, 0.8);
        // 0 % set in Plasma is the user's volume, not the app's mute.
        change_stream_elsewhere(&sink, |sink| sink.set_property("volume", 0.0_f64));
        engine.runtime.handle_stream_volume_reports();
        assert_eq!(engine.runtime.snapshot.volume, 0.0);
        assert!(engine.events.try_iter().any(|event| matches!(
            event,
            PlaybackEvent::OutsideVolume { level, .. } if level == 0.0
        )));
    }

    #[test]
    fn a_volume_set_elsewhere_before_one_set_in_the_app_does_not_replace_it() {
        let fixtures = Fixtures::new("outside-volume-before-app");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        let sink = stream_sink(&engine.runtime.playbin);
        // 66 % in Plasma is read, and waits, as the user's 30 % arrives and
        // is taken first; its fade has not written yet.
        change_stream_elsewhere(&sink, |sink| sink.set_property("volume", server_gain(0.66)));
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.3));
        let now = Instant::now();
        engine.runtime.poll_volume_ramp(now);
        assert!(engine.runtime.volume_ramp_pending());
        engine.runtime.handle_stream_volume_reports();
        assert_eq!(engine.runtime.snapshot.volume, 0.3);
        assert!(
            (engine.runtime.target_volume - super::super::volume_level_to_gain(0.3)).abs()
                < f32::EPSILON
        );
        assert!(!engine
            .events
            .try_iter()
            .any(|event| matches!(event, PlaybackEvent::OutsideVolume { .. })));
        // The fade goes on to the user's volume.
        engine
            .runtime
            .poll_volume_ramp(now + Duration::from_secs(1));
        let gain = f64::from(super::super::volume_level_to_gain(0.3));
        assert!((sink.property::<f64>("volume") - gain).abs() < 1e-6);
    }

    #[test]
    fn the_same_volume_set_in_the_app_after_one_set_elsewhere_plays() {
        // At 80 %, 66 % set in Plasma waits to be taken in as the user sets
        // 80 % again, such as by releasing the slider where it was.
        let fixtures = Fixtures::new("outside-volume-then-same");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.8));
        engine.play_until_opened(vec![a], RepeatMode::Off);
        engine.finish_fade();
        let sink = stream_sink(&engine.runtime.playbin);
        change_stream_elsewhere(&sink, |sink| sink.set_property("volume", server_gain(0.66)));
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.8));
        engine.runtime.handle_stream_volume_reports();
        let now = Instant::now();
        engine.runtime.poll_volume_ramp(now);
        engine
            .runtime
            .poll_volume_ramp(now + Duration::from_secs(1));
        assert_eq!(engine.runtime.snapshot.volume, 0.8);
        let gain = f64::from(super::super::volume_level_to_gain(0.8));
        assert!(
            (sink.property::<f64>("volume") - gain).abs() < 1e-6,
            "the stream stayed at {}",
            sink.property::<f64>("volume")
        );
    }

    #[test]
    fn a_volume_set_elsewhere_while_a_run_is_silenced_waits_until_it_plays() {
        let fixtures = Fixtures::new("outside-volume-silenced");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.play_until_opened(vec![a, b], RepeatMode::Off);
        engine.finish_fade();
        engine.runtime.apply_command(PlaybackCommand::Pause);
        // A track picked while paused, silenced until it plays.
        engine.runtime.apply_command(PlaybackCommand::PlayAt(1));
        engine.wait_until("row 1 did not preroll", |runtime| {
            runtime.pipeline_prerolled()
        });
        assert!(engine.runtime.output_silenced());
        let sink = stream_sink(&engine.runtime.playbin);
        change_stream_elsewhere(&sink, |sink| sink.set_property("volume", server_gain(0.5)));
        engine.runtime.handle_stream_volume_reports();
        assert_eq!(engine.runtime.snapshot.volume, 0.5);
        // The stream is silent again until the run plays, then plays at
        // once at the volume.
        assert!(engine.runtime.output_silenced());
        assert!(sink.property::<f64>("volume").abs() < f64::EPSILON);
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_plays_at_once_at(0.5);
    }

    #[test]
    fn a_cued_start_within_a_track_fades_in_on_an_output_that_applies_the_volume() {
        // Within a track, a start from a preroll silenced for the cue fades
        // in, also after a volume change while paused.
        let fixtures = Fixtures::new("cue-within-fades");
        let a = fixtures.wav("a.wav", 4_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        engine.cue_and_wait(vec![a], millis(2_000));
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.6));
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.assert_fades_in_from_silence();
    }

    impl DirectEngine {
        /// Handle bus messages, poll, and step fades as the engine loop
        /// does, until `done` holds, or panic with a report of `what` was
        /// awaited.
        #[track_caller]
        fn run_until(&mut self, what: &str, mut done: impl FnMut(&GstPlaybackRuntime) -> bool) {
            let deadline = Instant::now() + TIMEOUT;
            while !done(&self.runtime) {
                assert!(Instant::now() < deadline, "{}", self.report(what));
                if let Some(message) = self.bus.timed_pop(gst::ClockTime::from_mseconds(5)) {
                    self.runtime.handle_bus_message(&message);
                }
                self.runtime.poll();
                self.runtime.poll_volume_ramp(Instant::now());
            }
        }
    }

    #[test]
    fn play_before_a_track_picked_while_paused_prerolls_waits_for_its_output() {
        // The output picks its sink only as the run prerolls, so Play waits
        // for the preroll to decide how the track comes up: at once from
        // its start where the output applies the volume, otherwise with the
        // fade-in from silence.
        for test_output in TestOutput::ALL {
            let fixtures = Fixtures::new(&format!("picked-unprerolled-{test_output:?}"));
            let a = fixtures.wav("a.wav", 4_000);
            let b = fixtures.wav("b.wav", 4_000);
            let mut engine = DirectEngine::start_with_output(test_output.build());
            engine.play_until_opened(vec![a, b.clone()], RepeatMode::Off);
            engine.finish_fade();
            engine.runtime.apply_command(PlaybackCommand::Pause);
            let hold = hold_reads(&b);
            engine.runtime.apply_command(PlaybackCommand::PlayAt(1));
            engine.wait_until("no read of row 1 was held", |_| hold.holds_a_read());
            assert_eq!(engine.runtime.output_applies_volume(), None);

            // Paused again before the preroll, the run stays paused.
            engine.runtime.apply_command(PlaybackCommand::Play);
            assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
            assert_eq!(engine.runtime.output_rise, OutputRise::SilencedUntilPreroll);
            engine.runtime.apply_command(PlaybackCommand::Pause);
            assert_eq!(engine.runtime.output_rise, OutputRise::Silenced);

            engine.runtime.apply_command(PlaybackCommand::Play);
            assert_eq!(engine.runtime.output_rise, OutputRise::SilencedUntilPreroll);
            // Play again, as a second request over MPRIS does, still waits.
            engine.runtime.apply_command(PlaybackCommand::Play);
            assert_eq!(engine.runtime.output_rise, OutputRise::SilencedUntilPreroll);
            // The run is not asked to play before it has prerolled.
            assert_eq!(engine.runtime.playbin.pending_state(), gst::State::Paused);
            assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
            assert!(!engine.runtime.volume_ramp_pending());
            hold.release();
            engine.wait_until("the run did not preroll", |runtime| {
                runtime.output_rise != OutputRise::SilencedUntilPreroll
            });
            assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
            match test_output {
                TestOutput::AppliesVolume => engine.assert_plays_at_once_at(1.0),
                TestOutput::Fake => engine.assert_fades_in_from_silence(),
            }
        }
    }

    /// Start a fade-in from silence within a track on an output that
    /// applies the volume, pause it partway, and return the engine, its
    /// rendered buffers, how many it had rendered when it paused, and the
    /// fixtures it plays.
    fn pause_partway_through_a_fade_in(
    ) -> (DirectEngine, Arc<Mutex<Vec<OutputBuffer>>>, usize, Fixtures) {
        let fixtures = Fixtures::new("paused-fade-in");
        let a = fixtures.wav_at("a.wav", 4_000, 48_000);
        let mut engine = DirectEngine::start_with_output(volume_applying_output);
        let output = record_rendered_at_volume(&engine.runtime.playbin);
        engine.cue_and_wait(vec![a], millis(2_000));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_confirmed_playing();
        // Two thirds of the way up the 90 ms fade.
        let now = Instant::now();
        engine.runtime.poll_volume_ramp(now);
        engine.runtime.poll_volume_ramp(now + millis(60));
        let gain = f64::from(engine.runtime.applied_volume);
        assert!(gain > 0.2, "{gain}");
        engine.wait_until("nothing played at the partway level", |_| {
            output
                .lock()
                .unwrap()
                .iter()
                .any(|buffer| (buffer.peak - WAV_PEAK * gain).abs() < WAV_PEAK * 0.01)
        });
        engine.runtime.apply_command(PlaybackCommand::Pause);
        assert!(engine.runtime.startup_gain_ramp());
        let paused_at = output.lock().unwrap().len();
        (engine, output, paused_at, fixtures)
    }

    #[test]
    fn muting_while_a_fade_in_is_paused_silences_the_resume() {
        let (mut engine, output, paused_at, _fixtures) = pause_partway_through_a_fade_in();
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.0));
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
        assert!(engine.runtime.playbin.property::<f64>("volume").abs() < f64::EPSILON);
        let resumed_from = engine.runtime.snapshot.position;
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.run_until("playback did not resume for 0.5 s", |runtime| {
            runtime.playing_state_requested_at.is_none()
                && runtime.snapshot.position >= resumed_from + millis(500)
        });
        let buffers = output.lock().unwrap();
        assert_at_gain(&buffers[paused_at..], 0.0);
    }

    #[test]
    fn unmuting_while_a_fade_in_is_paused_fades_in_on_resume() {
        let (mut engine, output, paused_at, _fixtures) = pause_partway_through_a_fade_in();
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.0));
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(1.0));
        let resumed_from = engine.runtime.snapshot.position;
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.run_until("playback did not resume for 0.5 s", |runtime| {
            runtime.playing_state_requested_at.is_none()
                && runtime.snapshot.position >= resumed_from + millis(500)
        });
        // The fade-in starts again from the silence of the mute, and rises
        // to the volume without a step past it.
        let buffers = output.lock().unwrap();
        let resumed = &buffers[paused_at..];
        assert!(resumed[0].peak < WAV_PEAK * 0.1, "{resumed:?}");
        assert_fades_in(resumed);
        assert!(
            resumed.iter().all(|buffer| buffer.peak <= WAV_PEAK * 1.01),
            "{resumed:?}"
        );
    }

    test_on_each_output!(
        restart_for_a_seek_during_a_fade_fades_in_from_silence,
        restart_for_a_seek_during_a_fade_fades_in_from_silence_on
    );

    fn restart_for_a_seek_during_a_fade_fades_in_from_silence_on(test_output: TestOutput) {
        let fixtures = Fixtures::new(&format!("restart-fade-{test_output:?}"));
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_500);
        let mut engine = DirectEngine::start_with_output(test_output.build());
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.5));
        let mut hold = engine.hold_seek_of_a_restart(vec![a, b]);
        // The restart silenced the output, which stays silent while the run
        // prerolls, so the buffer it prerolls mid-track is not held at a
        // partial gain.
        engine.assert_output_held_silent();
        engine
            .runtime
            .apply_command(PlaybackCommand::SetVolume(0.6));
        engine.assert_output_held_silent();
        hold.release();
        engine.wait_until("the restart did not play", |runtime| {
            runtime.restart.is_none()
        });
        assert_eq!(engine.runtime.snapshot.state, PlaybackState::Playing);
        engine.assert_fades_in_from_silence();
    }

    #[test]
    fn fade_in_waits_for_a_cued_pipeline_slow_to_start() {
        // A first read that takes long, as from a slow drive or under load,
        // holds a cued track back from playing for longer than the fade.
        // Paused before it plays, the track fades in once it plays after
        // the resume.
        for pause_first in [false, true] {
            let fixtures = Fixtures::new(&format!("slow-start-fade-{pause_first}"));
            let a = fixtures.wav("a.wav", 4_000);
            let mut engine = DirectEngine::start();
            engine
                .runtime
                .apply_command(PlaybackCommand::LoadQueue(vec![a.clone()]));
            let hold = hold_reads(&a);
            engine.runtime.apply_command(PlaybackCommand::Cue {
                position: millis(2_000),
                expected: FileStamp::of(&a).expect("stamp"),
            });
            engine.runtime.apply_command(PlaybackCommand::Play);
            engine.wait_until("no read was held", |_| hold.holds_a_read());
            if pause_first {
                engine.runtime.apply_command(PlaybackCommand::Pause);
                assert_eq!(engine.runtime.snapshot.state, PlaybackState::Paused);
                engine
                    .runtime
                    .apply_command(PlaybackCommand::SetVolume(0.5));
                // The paused engine does not wake to step the fade.
                assert_ne!(
                    engine.runtime.command_wait_timeout(Instant::now()),
                    Some(VOLUME_RAMP_TICK)
                );
                let now = Instant::now();
                engine.runtime.poll_volume_ramp(now);
                engine
                    .runtime
                    .poll_volume_ramp(now + Duration::from_secs(1));
                assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
                engine.runtime.apply_command(PlaybackCommand::Play);
            }
            // The track fades in from where it was cued once it plays.
            hold.release();
            engine.wait_until("the cue did not land", |runtime| runtime.restart.is_none());
            assert!(engine.runtime.snapshot.position >= millis(1_900));
            engine.assert_fades_in_from_silence();
        }
    }

    impl DirectEngine {
        /// Assert that the silence hold of a track start, then its fade-in
        /// to volume level 0.5, run for `hold` of playback, however long
        /// ago the pipeline was asked to play.
        #[track_caller]
        fn assert_holds_silence_for(&mut self, hold: Duration) {
            self.wait_until_confirmed_playing();
            let later = Instant::now() + Duration::from_secs(2);
            self.runtime.poll_volume_ramp(later);
            self.runtime.poll_volume_ramp(later + hold - millis(5));
            assert!(self.runtime.applied_volume.abs() < f32::EPSILON);
            assert!(self.runtime.playbin.property::<f64>("volume").abs() < f64::EPSILON);
            assert_eq!(
                self.runtime.command_wait_timeout(Instant::now()),
                Some(VOLUME_RAMP_TICK)
            );
            // The hold ends, and the 90 ms startup fade starts its clock.
            self.runtime.poll_volume_ramp(later + hold);
            assert!(self.runtime.applied_volume.abs() < f32::EPSILON);
            self.runtime.poll_volume_ramp(later + hold + millis(30));
            let level = super::super::volume_gain_to_level(self.runtime.applied_volume);
            assert!((level - 1.0 / 3.0).abs() < 1e-3, "level {level}");
        }

        /// Pause, and assert that the paused engine neither wakes to step
        /// the silence hold, nor at all, nor lets the hold run.
        #[track_caller]
        fn pause_during_the_hold(&mut self, now: Instant) {
            self.runtime.apply_command(PlaybackCommand::Pause);
            assert_eq!(self.runtime.snapshot.state, PlaybackState::Paused);
            self.runtime.poll_volume_ramp(now);
            assert_eq!(self.runtime.command_wait_timeout(Instant::now()), None);
            self.runtime.poll_volume_ramp(now + Duration::from_secs(3));
            assert_eq!(self.runtime.command_wait_timeout(Instant::now()), None);
            assert!(self.runtime.applied_volume.abs() < f32::EPSILON);
            self.runtime.apply_command(PlaybackCommand::Play);
        }
    }

    #[test]
    fn raw_surround_hold_waits_for_a_pipeline_slow_to_start() {
        // A first read that takes long holds the pipeline back from playing
        // for longer than the silence hold of an AC3 track start. The hold
        // runs once the pipeline plays. Paused before it plays, the track
        // holds silence once it plays after the resume.
        for pause_first in [false, true] {
            let fixtures = Fixtures::new(&format!("slow-start-hold-{pause_first}"));
            let a = fixtures.ac3("a.ac3");
            let mut engine = DirectEngine::start();
            let hold = hold_reads(&a);
            engine
                .runtime
                .apply_command(PlaybackCommand::LoadQueue(vec![a]));
            engine.runtime.apply_command(PlaybackCommand::Play);
            engine.wait_until("no read was held", |_| hold.holds_a_read());
            let now = Instant::now();
            engine.runtime.poll_volume_ramp(now);
            engine
                .runtime
                .poll_volume_ramp(now + Duration::from_secs(1));
            assert!(
                engine.runtime.applied_volume.abs() < f32::EPSILON,
                "pause_first={pause_first}"
            );
            if pause_first {
                engine.pause_during_the_hold(now + Duration::from_secs(1));
            }

            hold.release();
            engine.assert_holds_silence_for(RAW_SURROUND_START_HOLD);
        }
    }

    #[test]
    fn raw_surround_hold_paused_goes_on_after_the_resume() {
        let fixtures = Fixtures::new("paused-hold");
        let a = fixtures.ac3("a.ac3");
        let mut engine = DirectEngine::start();
        engine
            .runtime
            .apply_command(PlaybackCommand::LoadQueue(vec![a]));
        engine.runtime.apply_command(PlaybackCommand::Play);
        engine.wait_until_confirmed_playing();
        let now = Instant::now();
        engine.runtime.poll_volume_ramp(now);
        engine.runtime.poll_volume_ramp(now + millis(30));
        assert!(engine.runtime.applied_volume.abs() < f32::EPSILON);
        assert_eq!(
            engine.runtime.command_wait_timeout(Instant::now()),
            Some(VOLUME_RAMP_TICK)
        );

        engine.pause_during_the_hold(now + millis(40));
        // The rest of the hold runs once the pipeline plays again.
        engine.assert_holds_silence_for(RAW_SURROUND_START_HOLD - millis(30));
    }

    /// How long the file of a stopped source may stay open before the
    /// engines of the tests of reads that do not return report it.
    const TEST_RELEASE_REPORT_AFTER: Duration = Duration::from_millis(300);

    impl Engine {
        /// Start an engine that reports a read left behind once it has
        /// taken `TEST_RELEASE_REPORT_AFTER`.
        fn start_reporting_releases_soon() -> Self {
            Self::start_configured(|runtime| {
                runtime.release_report_after = TEST_RELEASE_REPORT_AFTER;
            })
        }

        /// Play `queue` until its first track has played a moment, then
        /// hold the reads of the track's file, as a drive or network share
        /// that stopped answering would, until a read is held.
        fn play_until_read_held(&mut self, queue: Vec<PathBuf>) -> Arc<Hold> {
            let first = queue[0].clone();
            self.send(PlaybackCommand::LoadQueue(queue));
            self.send(PlaybackCommand::Play);
            self.wait_until("the first track did not play", |engine| {
                engine.snapshot.state == PlaybackState::Playing
                    && engine.snapshot.current_queue_index == Some(0)
                    && engine.snapshot.position >= millis(300)
            });
            let hold = hold_reads(&first);
            self.wait_until("no read of the first track was held", |_| {
                hold.holds_a_read()
            });
            hold
        }

        /// Wait until the engine plays the row `index` from its start.
        #[track_caller]
        fn wait_until_row_plays(&mut self, index: usize) {
            self.wait_until(&format!("row {index} did not play"), |engine| {
                engine.snapshot.state == PlaybackState::Playing
                    && engine.snapshot.current_queue_index == Some(index)
                    && engine.snapshot.position >= millis(300)
            });
        }

        /// The errors that report a file whose read did not return.
        fn not_released(&self) -> Vec<&PlaybackError> {
            self.errors
                .iter()
                .filter(|error| error.outcome == PlaybackErrorOutcome::NotReleased)
                .collect()
        }

        /// Stop the engine, as the bridge does when the app quits, and wait
        /// for what it left behind. Returns that and how long it took.
        fn quit(self) -> (EngineExit, Duration) {
            let started = Instant::now();
            drop(self.commands);
            let (exit_tx, exit) = bounded(1);
            let thread = self.thread;
            std::thread::spawn(move || {
                let _ = exit_tx.send(thread.join());
            });
            let exit = exit
                .recv_timeout(TIMEOUT)
                .expect("the engine stopped")
                .expect("the engine did not panic");
            (exit, started.elapsed())
        }
    }

    impl Engine {
        /// Start an engine, and the count of its loop's wakes.
        fn start_counting_wakes() -> (Self, Arc<AtomicU64>) {
            let mut wakes = None;
            let engine = Self::start_configured(|runtime| {
                wakes = Some(Arc::clone(&runtime.wakes));
            });
            (engine, wakes.expect("the runtime was configured"))
        }

        /// Record what the engine reports until `done` holds, without
        /// polling it, as the bridge does not while playback is paused or
        /// stopped, or panic with a report of `what` was awaited.
        #[track_caller]
        fn listen_until(&mut self, what: &str, mut done: impl FnMut(&Self) -> bool) {
            let deadline = Instant::now() + TIMEOUT;
            while !done(self) {
                assert!(Instant::now() < deadline, "{}", self.report(what));
                if let Ok(event) = self.events.recv_timeout(millis(20)) {
                    self.last_event_at = Some(Instant::now());
                    self.record(event);
                }
            }
        }

        /// Assert that the engine, with nothing to do, sleeps until
        /// something wakes it; `wakes` counts the wakes of its loop.
        #[track_caller]
        fn assert_sleeps(&mut self, wakes: &AtomicU64) {
            // The engine has taken every command sent, the pipeline has
            // reached its state, and the engine has taken the messages of
            // the change. A wake for the last of them may still be on its
            // way, and one more for a message it took in the same drain;
            // with a timer, it would wake far more often. A snapshot that
            // the test awaited can predate the last command: a failure
            // that stopped the engine reports Stopped before a Stop is
            // taken.
            let bus = self.playbin.bus().unwrap();
            self.listen_until("the pipeline did not settle", |engine| {
                let (result, _, pending) = engine.playbin.state(gst::ClockTime::ZERO);
                engine.commands.is_empty()
                    && result.is_ok()
                    && pending == gst::State::VoidPending
                    && !bus.have_pending()
            });
            let before = wakes.load(Ordering::Relaxed);
            std::thread::sleep(millis(1_000));
            let woken = wakes.load(Ordering::Relaxed) - before;
            assert!(
                woken <= 2,
                "the {:?} engine woke {woken} times in 1 s",
                self.snapshot.state
            );
        }
    }

    #[test]
    fn paused_or_stopped_engine_sleeps_until_a_command_or_bus_message() {
        let fixtures = Fixtures::new("idle-wakes");
        let a = fixtures.wav("a.wav", 20_000);
        let (mut engine, wakes) = Engine::start_counting_wakes();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(0);

        engine.send(PlaybackCommand::Pause);
        engine.listen_until("pause did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Paused && !engine.snapshot.position_advancing
        });
        engine.assert_sleeps(&wakes);
        // A command wakes it.
        engine.send(PlaybackCommand::SetVolume(0.5));
        engine.listen_until("the volume did not change", |engine| {
            (engine.snapshot.volume - 0.5).abs() < f32::EPSILON
        });
        // The bus tells where a paused seek landed.
        engine.send(PlaybackCommand::Seek(millis(5_000)));
        engine.listen_until("the paused seek did not land", |engine| {
            engine.snapshot.seek_serial > 0
                && engine.snapshot.seek_landed_serial == engine.snapshot.seek_serial
        });
        assert!(
            engine.snapshot.position.abs_diff(millis(5_000)) < millis(500),
            "{:?}",
            engine.snapshot.position
        );
        assert_eq!(engine.snapshot.state, PlaybackState::Paused);
        engine.assert_sleeps(&wakes);
        // So does a bus message posted on another thread, such as an error.
        engine.post_shared_error(gst::StreamError::Decode, "decoding failed");
        engine.listen_until("the error was not handled", |engine| {
            !engine.errors.is_empty()
        });

        // The error stopped the track, which has no successor, so Stopped
        // can arrive before the engine takes the Stop.
        engine.send(PlaybackCommand::Stop);
        engine.listen_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        engine.assert_sleeps(&wakes);
        // A restored session cues the stopped track paused, and learns its
        // duration from the bus. The paused seek landed before, so only a
        // landing after it is the cue's.
        let landed = engine.seeked.len();
        engine.send(PlaybackCommand::Cue {
            position: millis(2_500),
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.listen_until("the cue did not land", |engine| {
            engine.seeked.len() > landed
                && engine.snapshot.state == PlaybackState::Paused
                && engine.snapshot.duration.abs_diff(millis(20_000)) < millis(100)
        });
        assert!(
            engine.seeked[landed].abs_diff(millis(2_500)) < millis(50),
            "{:?}",
            engine.seeked
        );
        engine.assert_sleeps(&wakes);
        // Play resumes from the cue.
        engine.send(PlaybackCommand::Play);
        engine.wait_until("the cued track did not play on", |engine| {
            engine.snapshot.state == PlaybackState::Playing
                && engine.snapshot.position >= millis(2_800)
        });
        let (exit, took) = engine.quit();
        assert_eq!(exit, EngineExit::default());
        assert!(took < Duration::from_secs(2), "{took:?}");
    }

    #[test]
    fn a_paused_cue_that_never_prerolls_fails_without_being_polled() {
        let fixtures = Fixtures::new("cue-stalled");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start_configured(|runtime| {
            runtime.playing_state_timeout = millis(1_000);
        });
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        // As a restored session on a share that stopped answering: the
        // first read of the cued run does not return, and nothing fails.
        let hold = hold_reads(&a);
        engine.send(PlaybackCommand::Cue {
            position: millis(2_500),
            expected: FileStamp::of(&a).expect("stamp"),
        });
        engine.listen_until("no read of the cued run was held", |_| hold.holds_a_read());
        engine.listen_until("the stalled cue was not reported", |engine| {
            !engine.errors.is_empty() && engine.snapshot.state == PlaybackState::Stopped
        });
        let error = &engine.errors[0];
        assert_eq!(error.path.as_deref(), Some(a.as_path()));
        assert_eq!(error.outcome, PlaybackErrorOutcome::Stopped);
        assert_eq!(error.detail, "playback did not start within 1 s");

        hold.release();
        wait_until_reader_ends(&a);
        let (exit, _) = engine.quit();
        assert_eq!(exit, EngineExit::default());
    }

    #[test]
    fn play_pressed_during_playback_keeps_playing() {
        let fixtures = Fixtures::new("play-while-playing");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start_configured(|runtime| {
            runtime.playing_state_timeout = millis(1_000);
        });
        engine.send(PlaybackCommand::LoadQueue(vec![a]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(0);
        engine.wait_until("the pipeline did not settle in Playing", |engine| {
            engine.playbin.current_state() == gst::State::Playing
                && engine.playbin.pending_state() == gst::State::VoidPending
        });

        // The pipeline already plays, so no state change confirms this.
        engine.send(PlaybackCommand::Play);
        let pressed_at = engine.snapshot.position;
        // Well past the time playback may take to start.
        engine.wait_until("playback did not go on past the timeout", |engine| {
            !engine.errors.is_empty() || engine.snapshot.position >= pressed_at + millis(1_800)
        });
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
        assert_eq!(engine.snapshot.state, PlaybackState::Playing);
        assert_eq!(engine.snapshot.current_queue_index, Some(0));
        let (exit, _) = engine.quit();
        assert_eq!(exit, EngineExit::default());
    }

    #[test]
    fn a_run_that_never_plays_is_reported_however_often_play_is_pressed() {
        let fixtures = Fixtures::new("play-stalled");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start_configured(|runtime| {
            runtime.playing_state_timeout = millis(1_000);
        });
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        // The first read of the run does not return, so it never plays.
        let hold = hold_reads(&a);
        engine.send(PlaybackCommand::Play);
        engine.listen_until("no read of the run was held", |_| hold.holds_a_read());
        // Pressing Play again and again, more often than the timeout, does
        // not put off the report.
        let mut pressed_at = Instant::now();
        engine.listen_until("the stalled run was not reported", |engine| {
            if engine.errors.is_empty() && pressed_at.elapsed() >= millis(300) {
                engine.send(PlaybackCommand::Play);
                pressed_at = Instant::now();
            }
            !engine.errors.is_empty()
        });
        assert_eq!(engine.errors.len(), 1, "{:?}", engine.errors);
        let error = &engine.errors[0];
        assert_eq!(error.path.as_deref(), Some(a.as_path()));
        assert_eq!(error.detail, "playback did not start within 1 s");

        hold.release();
        wait_until_reader_ends(&a);
        let (exit, _) = engine.quit();
        assert_eq!(exit, EngineExit::default());
    }

    #[test]
    fn a_stopped_engine_frees_its_pipeline() {
        let fixtures = Fixtures::new("engine-freed");
        let a = fixtures.wav("a.wav", 20_000);
        let (analysis_tx, _analysis) = unbounded();
        let (event_tx, events) = unbounded();
        let (runtime, bus) = start_gst_engine(event_tx, analysis_tx, || Ok((fake_output()?, None)))
            .expect("engine starts");
        let playbin = runtime.playbin.downgrade();
        let (commands, command_rx) = unbounded();
        let thread = std::thread::spawn(move || run_gst_engine(runtime, &bus, &command_rx));
        commands.send(PlaybackCommand::LoadQueue(vec![a])).unwrap();
        commands.send(PlaybackCommand::Play).unwrap();
        let deadline = Instant::now() + TIMEOUT;
        loop {
            assert!(Instant::now() < deadline, "the track did not play");
            commands.send(PlaybackCommand::Poll).unwrap();
            if let Ok(PlaybackEvent::Snapshot(snapshot)) = events.recv_timeout(millis(20)) {
                if snapshot.state == PlaybackState::Playing && snapshot.position >= millis(300) {
                    break;
                }
            }
        }

        drop(commands);
        assert_eq!(
            thread.join().expect("the engine stopped"),
            EngineExit::default()
        );
        // The messages of the pipeline's last state changes, which hold it,
        // do not keep it alive.
        let deadline = Instant::now() + TIMEOUT;
        while playbin.upgrade().is_some() {
            assert!(
                Instant::now() < deadline,
                "the stopped engine's pipeline was not freed"
            );
            std::thread::sleep(millis(10));
        }
    }

    #[test]
    fn stopped_engine_reports_a_file_it_cannot_release_without_being_polled() {
        let fixtures = Fixtures::new("held-read-stopped");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start_reporting_releases_soon();
        let hold = engine.play_until_read_held(vec![a.clone()]);

        // The stopped engine sleeps until the file is due to be reported.
        engine.send(PlaybackCommand::Stop);
        engine.listen_until("the read of A was not reported", |engine| {
            !engine.not_released().is_empty()
        });
        assert_eq!(engine.snapshot.state, PlaybackState::Stopped);
        let reported = engine.not_released();
        assert_eq!(reported.len(), 1, "{reported:?}");
        assert_eq!(reported[0].path.as_deref(), Some(a.as_path()));

        hold.release();
        wait_until_reader_ends(&a);
        let (exit, _) = engine.quit();
        assert_eq!(exit, EngineExit::default());
    }

    #[track_caller]
    fn wait_until_reader_ends(file: &Path) {
        let deadline = Instant::now() + TIMEOUT;
        while reader_runs(file) {
            assert!(
                Instant::now() < deadline,
                "the reader of {} did not end",
                file.display()
            );
            std::thread::sleep(Duration::from_millis(10));
        }
    }

    #[test]
    fn next_while_a_read_does_not_return_plays_the_next_track() {
        let fixtures = Fixtures::new("held-read-next");
        let a = fixtures.wav("a.wav", 20_000);
        let b = fixtures.wav("b.wav", 4_000);
        let mut engine = Engine::start_reporting_releases_soon();
        let hold = engine.play_until_read_held(vec![a.clone(), b.clone()]);
        let readers = readers_started(&a);

        engine.send(PlaybackCommand::Next);
        engine.wait_until_row_plays(1);
        assert_eq!(engine.snapshot.current.as_deref(), Some(b.as_path()));
        assert!(hold.holds_a_read(), "B played while the read of A was held");
        // Commands go on taking effect.
        engine.send(PlaybackCommand::Pause);
        engine.wait_until("pause did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Paused
        });
        engine.send(PlaybackCommand::Play);
        engine.wait_until("play did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Playing && engine.snapshot.position_advancing
        });

        // The user hears of the file that stays open, once.
        engine.wait_until("the read of A was not reported", |engine| {
            !engine.not_released().is_empty()
        });
        let reported = engine.not_released();
        assert_eq!(reported.len(), 1, "{reported:?}");
        assert_eq!(reported[0].path.as_deref(), Some(a.as_path()));
        assert!(
            reported[0].message().starts_with(&format!(
                "Can't release \u{201c}{}\u{201d}: reading or closing it has not finished",
                a.display()
            )),
            "{}",
            reported[0].message()
        );
        assert!(
            !engine
                .errors
                .iter()
                .any(|error| error.outcome != PlaybackErrorOutcome::NotReleased),
            "{:?}",
            engine.errors
        );

        // Once the read returns, the file is closed and its reader ends.
        hold.release();
        wait_until_reader_ends(&a);
        assert_eq!(readers_started(&a), readers);
        assert_eq!(engine.snapshot.current_queue_index, Some(1));
        let (exit, _) = engine.quit();
        assert_eq!(exit, EngineExit::default());
    }

    #[test]
    fn switch_while_a_successors_read_does_not_return_plays_the_chosen_track() {
        let fixtures = Fixtures::new("held-read-successor");
        let a = fixtures.wav("a.wav", 4_000);
        let b = fixtures.wav("b.wav", 4_000);
        let c = fixtures.wav("c.wav", 4_000);
        let mut engine = Engine::start();
        // The successor's source finds the type of its file in a read that
        // does not return.
        let hold = hold_reads(&b);
        engine.send(PlaybackCommand::LoadQueue(vec![a, b.clone(), c.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_for_window(&b);
        engine.wait_until("no read of the successor was held", |_| hold.holds_a_read());
        engine.wait_until("the current track did not near its end", |engine| {
            engine.snapshot.position >= millis(3_000)
        });

        engine.send(PlaybackCommand::PlayAt(2));
        engine.wait_until_row_plays(2);
        assert_eq!(engine.snapshot.current.as_deref(), Some(c.as_path()));
        assert!(hold.holds_a_read(), "C played while the read of B was held");

        hold.release();
        wait_until_reader_ends(&b);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn stop_while_a_read_does_not_return_stops_and_plays_another_track() {
        let fixtures = Fixtures::new("held-read-stop");
        let a = fixtures.wav("a.wav", 20_000);
        let b = fixtures.wav("b.wav", 4_000);
        let mut engine = Engine::start();
        let hold = engine.play_until_read_held(vec![a.clone(), b.clone()]);

        engine.send(PlaybackCommand::Stop);
        engine.wait_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        assert!(hold.holds_a_read());
        engine.send(PlaybackCommand::PlayAt(1));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(1);
        assert!(hold.holds_a_read(), "B played while the read of A was held");

        hold.release();
        wait_until_reader_ends(&a);
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        wait_until_reader_ends(&b);
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn seek_while_a_read_does_not_return_lands_once_it_returns() {
        seek_while_a_read_does_not_return_lands_once_it_returns_of(false);
    }

    #[test]
    fn flac_seek_while_a_read_does_not_return_lands_once_it_returns() {
        seek_while_a_read_does_not_return_lands_once_it_returns_of(true);
    }

    fn seek_while_a_read_does_not_return_lands_once_it_returns_of(flac: bool) {
        let fixtures = Fixtures::new(if flac {
            "located-held-read"
        } else {
            "held-read-seek"
        });
        let a = fixtures.wav_or_flac(flac, "a", 20_000);
        let mut engine = Engine::start();
        let hold = engine.play_until_read_held(vec![a.clone()]);

        // A WAV seek flushes the source, which waits for the read no
        // longer, and its next read waits behind the held one. For FLAC
        // the engine locates the frame and seeks; the parser reads nothing
        // on the engine's thread, which goes on taking commands.
        engine.send(PlaybackCommand::Seek(millis(10_000)));
        engine.send(PlaybackCommand::SetVolume(0.5));
        engine.wait_until("the volume did not change", |engine| {
            (engine.snapshot.volume - 0.5).abs() < f32::EPSILON
        });
        assert!(engine.seeked.is_empty(), "{:?}", engine.seeked);
        assert!(hold.holds_a_read());
        if flac {
            engine.send(PlaybackCommand::Pause);
            engine.wait_until("pause did not take effect", |engine| {
                engine.snapshot.state == PlaybackState::Paused
            });
            engine.send(PlaybackCommand::Play);
        }

        hold.release();
        engine.wait_until("the seek did not land", |engine| !engine.seeked.is_empty());
        // A located seek lands on its frame.
        let tolerance = millis(if flac { 50 } else { 100 });
        assert!(
            engine.seeked[0].abs_diff(millis(10_000)) < tolerance,
            "{:?}",
            engine.seeked
        );
        engine.wait_until("playback did not go on after the seek", |engine| {
            engine.snapshot.position_advancing && engine.snapshot.position >= millis(10_300)
        });
        assert!(engine.errors.is_empty(), "{:?}", engine.errors);
    }

    #[test]
    fn presses_while_a_read_does_not_return_keep_one_reader_for_its_file() {
        let fixtures = Fixtures::new("held-read-presses");
        let a = fixtures.wav("a.wav", 20_000);
        let b = fixtures.wav("b.wav", 4_000);
        let mut engine = Engine::start();
        let hold = engine.play_until_read_held(vec![a.clone(), b.clone()]);
        let readers = readers_started(&a);

        // Each press starts a new run. The runs of A wait behind the held
        // read, in the reader that A's file already has.
        for _ in 0..6 {
            for (command, row) in [(PlaybackCommand::Next, 1), (PlaybackCommand::Previous, 0)] {
                let changes = engine.changes.len();
                engine.send(command);
                engine.wait_until("the press did not switch tracks", |engine| {
                    engine.changes.len() > changes
                        && engine.changes.last().map(|change| change.index) == Some(row)
                });
                assert_eq!(readers_started(&a), readers);
            }
        }
        engine.send(PlaybackCommand::Next);
        engine.wait_until_row_plays(1);
        assert!(hold.holds_a_read());
        assert_eq!(readers_started(&a), readers);
        assert!(reader_runs(&b));

        hold.release();
        wait_until_reader_ends(&a);
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        wait_until_reader_ends(&b);
        assert_eq!(readers_started(&a), readers);
    }

    #[test]
    fn quitting_while_a_read_does_not_return_reports_the_file_left_open() {
        let fixtures = Fixtures::new("held-read-quit");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start();
        let hold = engine.play_until_read_held(vec![a.clone()]);
        let (exit, took) = engine.quit();
        assert_eq!(exit.unreleased, vec![a.clone()]);
        // The engine waits for the read only briefly.
        assert!(
            took < EXIT_RELEASE_WAIT + Duration::from_secs(1),
            "{took:?}"
        );
        hold.release();
        wait_until_reader_ends(&a);
    }

    #[test]
    fn a_close_that_does_not_return_is_reported_and_leaves_the_file_open_at_quit() {
        let fixtures = Fixtures::new("held-close");
        let a = fixtures.wav("a.wav", 20_000);
        let mut engine = Engine::start_reporting_releases_soon();
        engine.send(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.send(PlaybackCommand::Play);
        engine.wait_until_row_plays(0);
        // The close waits for the drive, after any read has returned.
        let closing = crate::playback::file_source::test_support::hold(
            &a,
            crate::playback::file_source::test_support::Point::Close,
        );
        engine.send(PlaybackCommand::Stop);
        engine.wait_until("stop did not take effect", |engine| {
            engine.snapshot.state == PlaybackState::Stopped
        });
        engine.wait_until("the close of A was not reported", |engine| {
            !engine.not_released().is_empty()
        });
        assert_eq!(engine.not_released()[0].path.as_deref(), Some(a.as_path()));
        assert!(closing.holds());

        let (exit, took) = engine.quit();
        assert_eq!(exit.unreleased, vec![a.clone()]);
        assert!(
            took < EXIT_RELEASE_WAIT + Duration::from_secs(1),
            "{took:?}"
        );
        closing.release();
        wait_until_reader_ends(&a);
    }

    #[test]
    fn shutdown_tells_whether_playback_released_its_files() {
        let fixtures = Fixtures::new("held-read-shutdown");
        let a = fixtures.wav("a.wav", 20_000);
        let start = || {
            let (analysis_tx, analysis) = unbounded();
            let (engine, events) =
                crate::playback::PlaybackEngine::spawn(|event_tx, failure, exit_tx| {
                    spawn_engine_with_output(analysis_tx, event_tx, failure, exit_tx, || {
                        Ok((fake_output()?, None))
                    })
                });
            engine.command(PlaybackCommand::LoadQueue(vec![a.clone()]));
            engine.command(PlaybackCommand::Play);
            let deadline = Instant::now() + TIMEOUT;
            loop {
                assert!(Instant::now() < deadline, "playback did not start");
                engine.command(PlaybackCommand::Poll);
                if let Ok(PlaybackEvent::Snapshot(snapshot)) =
                    events.recv_timeout(Duration::from_millis(20))
                {
                    if snapshot.position_advancing && snapshot.position >= millis(300) {
                        break;
                    }
                }
            }
            (engine, events, analysis)
        };
        let shutdown_timeout = Duration::from_secs(2);

        let (mut engine, _events, _analysis) = start();
        assert_eq!(
            engine.shutdown(shutdown_timeout),
            crate::playback::PlaybackShutdown::Stopped
        );

        let (mut engine, _events, _analysis) = start();
        let hold = hold_reads(&a);
        let deadline = Instant::now() + TIMEOUT;
        while !hold.holds_a_read() {
            assert!(Instant::now() < deadline, "no read was held");
            std::thread::sleep(Duration::from_millis(10));
        }
        let outcome = engine.shutdown(shutdown_timeout);
        assert_eq!(
            outcome,
            crate::playback::PlaybackShutdown::Unreleased(vec![a.clone()])
        );
        let problem = outcome.problem().expect("a problem to report");
        assert!(problem.contains(&a.display().to_string()), "{problem}");
        hold.release();
        wait_until_reader_ends(&a);
    }

    /// The `ReplayGain` stage against a real playbin3, measured at the output.
    mod replay_gain {
        use lofty::tag::{ItemKey, TagType};

        use super::*;
        use crate::playback::gain_fixtures::{encode, wav_bytes, write_tag, Encoding};
        use crate::playback::replay_gain::{db_to_linear, GainChoice, GainSource};
        use crate::playback::{ReplayGainMode, ReplayGainSettings};

        /// The loudest sample of the sawtooth of the FLAC fixtures, at 16 bits.
        const SAWTOOTH_PEAK: f64 = 8_000.0;

        /// A buffer that reached the output: its frames and loudest sample.
        #[derive(Debug, Clone, Copy)]
        struct Played {
            frames: usize,
            peak: i32,
        }

        /// Record the buffers of each stream that reaches the output, which
        /// plays 16-bit mono audio.
        fn record_streams(playbin: &gst::Element) -> Arc<Mutex<Vec<Vec<Played>>>> {
            let streams = Arc::new(Mutex::new(Vec::new()));
            let recorded = Arc::clone(&streams);
            output_sink_pad(playbin).add_probe(
                gst::PadProbeType::BUFFER | gst::PadProbeType::EVENT_DOWNSTREAM,
                move |pad, info| {
                    let mut streams = recorded.lock().unwrap();
                    match &info.data {
                        Some(gst::PadProbeData::Event(event))
                            if event.type_() == gst::EventType::StreamStart =>
                        {
                            streams.push(Vec::new());
                        }
                        Some(gst::PadProbeData::Buffer(buffer)) => {
                            let caps = pad.current_caps().unwrap();
                            let structure = caps.structure(0).unwrap();
                            assert_eq!(structure.get::<&str>("format").unwrap(), "S16LE");
                            assert_eq!(structure.get::<i32>("channels").unwrap(), 1);
                            let map = buffer.map_readable().unwrap();
                            let peak = map
                                .chunks_exact(2)
                                .map(|s| i32::from(i16::from_le_bytes([s[0], s[1]])).abs())
                                .max()
                                .unwrap_or(0);
                            if let Some(stream) = streams.last_mut() {
                                stream.push(Played {
                                    frames: map.len() / 2,
                                    peak,
                                });
                            }
                        }
                        _ => {}
                    }
                    gst::PadProbeReturn::Ok
                },
            );
            streams
        }

        /// The loudest sample of the sawtooth at `db`.
        fn peak_at(db: f64) -> i32 {
            #[allow(clippy::cast_possible_truncation)]
            let peak = (SAWTOOTH_PEAK * db_to_linear(db)).round() as i32;
            peak
        }

        /// Whether the buffer plays the sawtooth at the loudest sample `peak`.
        /// A buffer shorter than the sawtooth's period of 40 frames may miss its
        /// loudest sample.
        fn plays_at(played: Played, peak: i32) -> bool {
            if played.frames >= 40 {
                played.peak.abs_diff(peak) <= 1
            } else {
                played.peak <= peak + 1
            }
        }

        fn settings(mode: ReplayGainMode, preamp_db: f32, untagged_db: f32) -> ReplayGainSettings {
            ReplayGainSettings {
                mode,
                preamp_db,
                untagged_db,
            }
        }

        impl Fixtures {
            /// The sawtooth of [`Fixtures::flac`] with Vorbis comments `items`.
            fn tagged_flac(&self, name: &str, millis: u32, items: &[(ItemKey, &str)]) -> PathBuf {
                let path = self.flac(name, millis);
                write_tag(&path, TagType::VorbisComments, items);
                path
            }
        }

        #[test]
        fn stopped_scrub_waits_for_the_tracks_gain_and_owns_the_playhead() {
            let fixtures = Fixtures::new("scrub-gain");
            let path = fixtures.tagged_flac(
                "quiet.flac",
                4000,
                &[(ItemKey::ReplayGainTrackGain, "-8 dB")],
            );
            let mut engine = DirectEngine::start();
            let r = &mut engine.runtime;
            r.set_replay_gain(settings(ReplayGainMode::Track, 0.0, 0.0));
            r.apply_command(PlaybackCommand::LoadQueue(vec![path]));
            r.scrub_command(ScrubCommand::Begin {
                id: 1,
                track_token: r.snapshot.track_token,
                origin: millis(500),
                rate: 1.0,
            });
            let initial = r.scrub.as_ref().unwrap().controls.lock().gain;
            engine.wait_until("cue and gain", |r| {
                !r.seek_pending() && r.snapshot.replay_gain.is_some()
            });
            assert_eq!(initial, None);
            let gain = engine.runtime.scrub_controls(1.0).gain.unwrap();
            assert!((gain - db_to_linear(-8.0)).abs() < 1e-6);
            // The cue of the paused playbin must not move analysis back
            // under the running scrub.
            assert!(!engine
                .events
                .try_iter()
                .any(|e| matches!(e, PlaybackEvent::Seeked { .. })));
        }

        #[test]
        fn each_gapless_successor_plays_at_its_own_gain_from_its_first_sample() {
            let fixtures = Fixtures::new("replay-gain-gapless");
            let loud = fixtures.tagged_flac(
                "loud.flac",
                4_000,
                &[(ItemKey::ReplayGainTrackGain, "-6.02 dB")],
            );
            let quiet = fixtures.tagged_flac(
                "quiet.flac",
                4_000,
                &[(ItemKey::ReplayGainTrackGain, "-12.04 dB")],
            );
            let untagged = fixtures.flac("untagged.flac", 4_500);
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Track,
                0.0,
                -9.0,
            )));
            engine.send(PlaybackCommand::LoadQueue(vec![
                loud,
                quiet.clone(),
                untagged.clone(),
            ]));
            engine.send(PlaybackCommand::Play);
            engine.wait_for_changes(3);
            assert_change(&engine.changes[1], &quiet, 1, Expect::Gapless);
            assert_change(&engine.changes[2], &untagged, 2, Expect::Gapless);
            engine.wait_until("the untagged track's gain was not reported", |engine| {
                engine.snapshot.replay_gain.is_some_and(|report| {
                    report.track_token == engine.changes[2].token
                        && report.applied.source == GainSource::Untagged
                })
            });
            engine.wait_until("the queue did not play to its end", |engine| {
                engine.snapshot.state == PlaybackState::Stopped
            });

            let gains = [-6.02, -12.04, -9.0];
            let streams = streams.lock().unwrap().clone();
            assert_eq!(streams.len(), 3, "{streams:?}");
            for (index, (stream, db)) in streams.iter().zip(gains).enumerate() {
                let peak = peak_at(db);
                assert!(
                    stream.len() > 10 && stream.iter().all(|played| plays_at(*played, peak)),
                    "stream {index} at {db} dB is not all at {peak}: {stream:?}"
                );
            }
            // The engine reported each track's gain with its own track, never
            // the previous one's.
            let mut reported = [false; 3];
            for snapshot in &engine.snapshots {
                let Some(report) = snapshot.replay_gain else {
                    continue;
                };
                assert_eq!(report.track_token, snapshot.track_token, "{snapshot:?}");
                let index = engine
                    .changes
                    .iter()
                    .position(|change| change.token == report.track_token)
                    .expect("a reported track");
                assert!(
                    (report.applied.applied_db - gains[index]).abs() < 1e-9,
                    "{index}: {report:?}"
                );
                reported[index] = true;
            }
            assert_eq!(reported, [true; 3]);
        }

        #[test]
        fn repeat_one_plays_each_pass_at_the_tracks_gain() {
            let fixtures = Fixtures::new("replay-gain-repeat-one");
            let track = fixtures.tagged_flac(
                "track.flac",
                4_000,
                &[(ItemKey::ReplayGainTrackGain, "-6.02 dB")],
            );
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Track,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
            engine.send(PlaybackCommand::LoadQueue(vec![track]));
            engine.send(PlaybackCommand::Play);
            let replay = engine.wait_for_changes(2);
            engine.wait_until("the second pass did not play", |engine| {
                engine.snapshot.position > Duration::from_millis(500)
                    && engine
                        .snapshot
                        .replay_gain
                        .is_some_and(|report| report.track_token == replay.token)
            });
            let streams = streams.lock().unwrap().clone();
            assert!(streams.len() >= 2, "{streams:?}");
            for (index, stream) in streams.iter().enumerate() {
                assert!(
                    !stream.is_empty()
                        && stream
                            .iter()
                            .all(|played| plays_at(*played, peak_at(-6.02))),
                    "pass {index}: {stream:?}"
                );
            }
        }

        #[test]
        fn a_settings_change_applies_from_the_next_buffer_and_a_seek_keeps_the_gain() {
            let fixtures = Fixtures::new("replay-gain-change");
            let track = fixtures.tagged_flac(
                "track.flac",
                12_000,
                &[
                    (ItemKey::ReplayGainTrackGain, "-6.02 dB"),
                    (ItemKey::ReplayGainTrackPeak, "0.500000"),
                    (ItemKey::ReplayGainAlbumGain, "-12.04 dB"),
                ],
            );
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            let played = || streams.lock().unwrap().concat();
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Track,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::LoadQueue(vec![track]));
            engine.send(PlaybackCommand::Play);
            engine.wait_until("track gain was not reported", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.applied.source == GainSource::Track)
            });
            let wait_for_peak = |engine: &mut Engine, peak: i32| {
                engine.wait_until(&format!("the output did not play at {peak}"), |_| {
                    played()
                        .last()
                        .is_some_and(|last| last.frames >= 40 && plays_at(*last, peak))
                });
            };
            wait_for_peak(&mut engine, peak_at(-6.02));

            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Album,
                0.0,
                0.0,
            )));
            wait_for_peak(&mut engine, peak_at(-12.04));
            engine.wait_until("album gain was not reported", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.applied.source == GainSource::Album)
            });
            // Every buffer plays at one gain or the other, the track gain's
            // before the album gain's.
            let buffers = played();
            let switch = buffers
                .iter()
                .position(|played| plays_at(*played, peak_at(-12.04)) && played.frames >= 40)
                .unwrap();
            assert!(
                buffers[..switch]
                    .iter()
                    .all(|played| plays_at(*played, peak_at(-6.02)))
                    && buffers[switch..]
                        .iter()
                        .all(|played| plays_at(*played, peak_at(-12.04))),
                "{buffers:?}"
            );

            let before_seek = played().len();
            engine.send(PlaybackCommand::Seek(Duration::from_secs(1)));
            engine.wait_until("the seek did not land", |engine| !engine.seeked.is_empty());
            engine.wait_until("the output did not play after the seek", |_| {
                played().len() > before_seek + 10
            });
            let after = played();
            assert!(
                after[switch..]
                    .iter()
                    .all(|played| plays_at(*played, peak_at(-12.04))),
                "{after:?}"
            );

            // The preamp would take the track to +9 dB, which the peak of 0.5
            // keeps at +6 dB.
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Track,
                15.0,
                0.0,
            )));
            wait_for_peak(&mut engine, 16_000);
            engine.wait_until("the peak's limit was not reported", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.applied.peak_limited)
            });

            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Off,
                15.0,
                0.0,
            )));
            wait_for_peak(&mut engine, peak_at(0.0));
            engine.wait_until("a gain was reported while off", |engine| {
                engine.snapshot.replay_gain.is_none()
            });
        }

        /// The track gain and the album gain of [`album_track`], 6 dB apart,
        /// so the output's level tells which one plays.
        const TRACK_DB: f64 = -6.02;
        const ALBUM_DB: f64 = -12.04;

        fn album_track(fixtures: &Fixtures, name: &str, millis: u32) -> PathBuf {
            fixtures.tagged_flac(
                name,
                millis,
                &[
                    (ItemKey::ReplayGainTrackGain, "-6.02 dB"),
                    (ItemKey::ReplayGainAlbumGain, "-12.04 dB"),
                ],
            )
        }

        /// The gains Auto chose that the engine reported for the track of
        /// `token`, in the order reported, each once.
        fn auto_choices(engine: &Engine, token: u64) -> Vec<Option<GainChoice>> {
            let mut choices = Vec::new();
            for report in engine.snapshots.iter().filter_map(|s| s.replay_gain) {
                if report.track_token == token && choices.last() != Some(&report.applied.auto) {
                    choices.push(report.applied.auto);
                }
            }
            choices
        }

        /// How a stream starts at the output.
        #[derive(Debug, Clone, Copy)]
        enum Start {
            /// A gapless successor: at its gain from its first sample.
            Gapless,
            /// A new run, which the engine starts silent and fades in: quieter
            /// for its first few buffers.
            Run,
        }

        /// The most buffers of 4608 frames, about 96 ms each, that a new run
        /// takes to come up to its level.
        const RUN_RISE_BUFFERS: usize = 6;

        /// Assert that each stream played at its gain in `expected`, every
        /// buffer of a gapless one and every buffer after the rise of a run.
        #[track_caller]
        fn assert_streams_at(streams: &[Vec<Played>], expected: &[(f64, Start)]) {
            assert_eq!(streams.len(), expected.len(), "{streams:?}");
            for (index, (stream, (db, start))) in streams.iter().zip(expected).enumerate() {
                let peak = peak_at(*db);
                let rise = match start {
                    Start::Gapless => 0,
                    Start::Run => stream
                        .iter()
                        .take(RUN_RISE_BUFFERS)
                        .take_while(|played| played.peak < peak - 1)
                        .count(),
                };
                assert!(
                    stream.len() > rise + 10
                        && stream[rise..].iter().all(|played| plays_at(*played, peak)),
                    "stream {index} at {db} dB is not all at {peak} after {rise} buffers: \
                     {stream:?}"
                );
            }
        }

        #[test]
        fn auto_plays_a_track_in_order_at_album_gain_and_its_shuffled_successor_at_track_gain() {
            let fixtures = Fixtures::new("replay-gain-auto-gapless");
            let first = album_track(&fixtures, "first.flac", 4_000);
            let picked = album_track(&fixtures, "picked.flac", 4_000);
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            // The first row plays as loaded; shuffle picks the one after it.
            engine.send(PlaybackCommand::SetShuffle(true));
            engine.send(PlaybackCommand::LoadQueue(vec![first, picked.clone()]));
            engine.send(PlaybackCommand::Play);
            assert_change(&engine.wait_for_changes(2), &picked, 1, Expect::Gapless);
            engine.wait_until("the queue did not play to its end", |engine| {
                engine.snapshot.state == PlaybackState::Stopped
            });

            // Each gain from its stream's first sample to its last.
            assert_streams_at(
                &streams.lock().unwrap(),
                &[(ALBUM_DB, Start::Run), (TRACK_DB, Start::Gapless)],
            );
            assert_eq!(
                auto_choices(&engine, engine.changes[0].token),
                [Some(GainChoice::Album)]
            );
            assert_eq!(
                auto_choices(&engine, engine.changes[1].token),
                [Some(GainChoice::Track)]
            );
        }

        #[test]
        fn auto_gives_a_track_the_user_picks_album_gain_also_with_shuffle_on() {
            let fixtures = Fixtures::new("replay-gain-auto-user-pick");
            let rows: Vec<PathBuf> = ["a.flac", "b.flac", "c.flac"]
                .iter()
                .map(|name| album_track(&fixtures, name, 12_000))
                .collect();
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::SetShuffle(true));
            engine.send(PlaybackCommand::LoadQueue(rows));
            engine.send(PlaybackCommand::Play);
            let wait_for_choice = |engine: &mut Engine, change: usize, choice: GainChoice| {
                let token = engine.wait_for_changes(change + 1).token;
                engine.wait_until(&format!("{choice:?} gain was not reported"), |engine| {
                    engine.snapshot.replay_gain.is_some_and(|report| {
                        report.track_token == token && report.applied.auto == Some(choice)
                    })
                });
                engine.wait_until("the stream did not play", |_| {
                    let streams = streams.lock().unwrap();
                    streams.len() == change + 1 && streams[change].len() > 10
                });
            };
            wait_for_choice(&mut engine, 0, GainChoice::Album);
            // Next picks at random.
            engine.send(PlaybackCommand::Next);
            wait_for_choice(&mut engine, 1, GainChoice::Track);
            // The user picks a row.
            let picked = (engine.changes[1].index + 1) % 3;
            engine.send(PlaybackCommand::PlayAt(picked));
            wait_for_choice(&mut engine, 2, GainChoice::Album);
            assert_eq!(engine.changes[2].index, picked);

            assert_streams_at(
                &streams.lock().unwrap(),
                &[
                    (ALBUM_DB, Start::Run),
                    (TRACK_DB, Start::Run),
                    (ALBUM_DB, Start::Run),
                ],
            );
        }

        /// A row marked to play next is no shuffle pick: Auto plays it at
        /// its album gain also with shuffle on, from its first sample.
        #[test]
        fn auto_plays_a_marked_row_at_album_gain_also_with_shuffle_on() {
            let fixtures = Fixtures::new("replay-gain-auto-play-next");
            let rows: Vec<PathBuf> = ["a.flac", "b.flac", "c.flac", "d.flac"]
                .iter()
                .map(|name| album_track(&fixtures, name, 4_000))
                .collect();
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::SetShuffle(true));
            engine.send(PlaybackCommand::LoadQueue(rows.clone()));
            engine.send(PlaybackCommand::TogglePlayNext(vec![2]));
            engine.send(PlaybackCommand::Play);
            let marked = engine.wait_for_changes(2);
            assert_change(&marked, &rows[2], 2, Expect::Gapless);
            assert_eq!(
                engine.queue.lock().unwrap().current_pick(),
                TrackPick::Other
            );
            engine.wait_until("the marked row's gain was not reported", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.track_token == marked.token)
            });
            engine.wait_until("the marked row did not play", |_| {
                let streams = streams.lock().unwrap();
                streams.len() >= 2 && streams[1].len() > 10
            });
            assert_eq!(
                auto_choices(&engine, marked.token),
                [Some(GainChoice::Album)]
            );
            assert_streams_at(
                &streams.lock().unwrap()[..2],
                &[(ALBUM_DB, Start::Run), (ALBUM_DB, Start::Gapless)],
            );
        }

        /// The staged shuffle pick, marked to play next, is no shuffle pick
        /// any more: it is staged again, so Auto plays it at its album gain
        /// rather than at the track gain it was handed over with.
        #[test]
        fn auto_plays_a_staged_shuffle_pick_marked_to_play_next_at_album_gain() {
            let fixtures = Fixtures::new("replay-gain-auto-mark-staged");
            let rows: Vec<PathBuf> = ["a.flac", "b.flac", "c.flac", "d.flac"]
                .iter()
                .map(|name| album_track(&fixtures, name, 4_000))
                .collect();
            let mut engine = Engine::start();
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::SetShuffle(true));
            engine.send(PlaybackCommand::LoadQueue(rows.clone()));
            engine.send(PlaybackCommand::Play);
            engine.wait_until("about-to-finish did not stage a pick", |engine| {
                !engine.prepared.is_empty()
            });
            let picked = engine.prepared[0].clone();
            let row = rows.iter().position(|path| *path == picked).unwrap();
            engine.wait_for_settled_window(&picked);
            engine.send(PlaybackCommand::TogglePlayNext(vec![row]));
            engine.wait_until("the staged pick was not cancelled", |engine| {
                engine.cancelled_staging == 1 && *engine.snapshot.play_next == [row]
            });
            let marked = engine.wait_for_changes(2);
            assert_change(&marked, &picked, row, Expect::Gapless);
            assert_eq!(
                engine.queue.lock().unwrap().current_pick(),
                TrackPick::Other
            );
            engine.wait_until("the marked row's gain was not reported", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.track_token == marked.token)
            });
            assert_eq!(
                auto_choices(&engine, marked.token),
                [Some(GainChoice::Album)]
            );
        }

        #[test]
        fn auto_keeps_a_shuffle_picks_track_gain_on_each_repeat_one_pass() {
            let fixtures = Fixtures::new("replay-gain-auto-repeat-one");
            let first = album_track(&fixtures, "first.flac", 3_000);
            let picked = album_track(&fixtures, "picked.flac", 3_000);
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::SetShuffle(true));
            engine.send(PlaybackCommand::SetRepeatMode(RepeatMode::One));
            engine.send(PlaybackCommand::LoadQueue(vec![first, picked.clone()]));
            engine.send(PlaybackCommand::Play);
            let token = engine.wait_for_changes(1).token;
            engine.wait_until("album gain was not reported", |engine| {
                engine.snapshot.replay_gain.is_some_and(|report| {
                    report.track_token == token && report.applied.auto == Some(GainChoice::Album)
                })
            });
            // Next picks the other row at random, which Repeat-One plays again.
            engine.send(PlaybackCommand::Next);
            let next = engine.wait_for_changes(2);
            assert_change(&next, &picked, 1, Expect::Manual);
            let replay = engine.wait_for_changes(3);
            assert_change(&replay, &picked, 1, Expect::Gapless);
            engine.wait_until("the second pass did not play", |engine| {
                engine
                    .snapshot
                    .replay_gain
                    .is_some_and(|report| report.track_token == replay.token)
                    && streams
                        .lock()
                        .unwrap()
                        .last()
                        .is_some_and(|pass| pass.len() > 12)
            });

            let streams = streams.lock().unwrap().clone();
            let passes = &streams[streams.len() - 2..];
            assert_streams_at(
                passes,
                &[(TRACK_DB, Start::Run), (TRACK_DB, Start::Gapless)],
            );
            for change in [&next, &replay] {
                assert_eq!(
                    auto_choices(&engine, change.token),
                    [Some(GainChoice::Track)],
                    "{change:?}"
                );
            }
        }

        /// Turning shuffle on drops the successor staged in the queue's
        /// order, which the pipeline was given, and restarts the current
        /// track: the track keeps its album gain, and the shuffle pick
        /// staged in the successor's place plays at its track gain.
        #[test]
        fn auto_takes_the_pick_of_the_successor_staged_after_a_shuffle_change() {
            let fixtures = Fixtures::new("replay-gain-auto-restaged");
            let first = album_track(&fixtures, "first.flac", 4_000);
            let next = album_track(&fixtures, "next.flac", 4_000);
            let mut engine = Engine::start();
            let streams = record_streams(&engine.playbin);
            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Auto,
                0.0,
                0.0,
            )));
            engine.send(PlaybackCommand::LoadQueue(vec![first, next.clone()]));
            engine.send(PlaybackCommand::Play);
            engine.wait_for_settled_window(&next);
            assert_eq!(streams.lock().unwrap().len(), 1);
            engine.send(PlaybackCommand::SetShuffle(true));
            assert_change(&engine.wait_for_changes(2), &next, 1, Expect::Gapless);
            engine.wait_until("the queue did not play to its end", |engine| {
                engine.snapshot.state == PlaybackState::Stopped
            });

            // The first track, the restart of it, then its successor.
            let streams = streams.lock().unwrap().clone();
            assert_streams_at(
                &streams,
                &[
                    (ALBUM_DB, Start::Run),
                    (ALBUM_DB, Start::Run),
                    (TRACK_DB, Start::Gapless),
                ],
            );
            assert_eq!(
                auto_choices(&engine, engine.changes[0].token),
                [Some(GainChoice::Album)]
            );
            assert_eq!(
                auto_choices(&engine, engine.changes[1].token),
                [Some(GainChoice::Track)]
            );
        }

        /// Record the format and samples of every buffer of 24-bit mono audio
        /// in 32 bits that reaches the output.
        fn record_samples(playbin: &gst::Element) -> Arc<Mutex<(Vec<String>, Vec<i32>)>> {
            let recorded = Arc::new(Mutex::new((Vec::new(), Vec::new())));
            let samples = Arc::clone(&recorded);
            output_sink_pad(playbin).add_probe(gst::PadProbeType::BUFFER, move |pad, info| {
                let Some(gst::PadProbeData::Buffer(buffer)) = &info.data else {
                    return gst::PadProbeReturn::Ok;
                };
                let caps = pad.current_caps().unwrap();
                let format = caps.structure(0).unwrap().get::<String>("format").unwrap();
                let map = buffer.map_readable().unwrap();
                let mut samples = samples.lock().unwrap();
                if format == "S24_32LE" {
                    samples.1.extend(
                        map.chunks_exact(4)
                            .map(|s| i32::from_le_bytes(s.try_into().unwrap())),
                    );
                }
                samples.0.push(format);
                gst::PadProbeReturn::Ok
            });
            recorded
        }

        /// With `ReplayGain` off, the output plays the decoder's samples as they
        /// are, in its format; with a gain, it still plays them in that format.
        /// The output controls its stream's volume, as the sound server's does,
        /// so the pipeline adds no volume element that takes other formats.
        #[test]
        fn off_plays_24_bit_audio_bit_for_bit_and_a_gain_keeps_its_format() {
            let fixtures = Fixtures::new("replay-gain-off");
            let samples: Vec<i32> = (0..48_000)
                .map(|frame| (frame % 40) * 100_000 - 2_000_000)
                .collect();
            let track = encode(
                &fixtures.dir,
                "deep.flac",
                &wav_bytes(48_000, 24, &samples),
                Encoding::Flac,
            );
            write_tag(
                &track,
                TagType::VorbisComments,
                &[(ItemKey::ReplayGainTrackGain, "-6.02 dB")],
            );
            let mut engine = Engine::start_with_output(volume_applying_output);
            let recorded = record_samples(&engine.playbin);
            let play_through = |engine: &mut Engine| {
                *recorded.lock().unwrap() = (Vec::new(), Vec::new());
                engine.send(PlaybackCommand::Play);
                engine.wait_until("the track did not play to its end", |_| {
                    recorded.lock().unwrap().1.len() >= samples.len()
                });
                engine.wait_until("the track did not stop", |engine| {
                    engine.snapshot.state == PlaybackState::Stopped
                });
                let (formats, played) = recorded.lock().unwrap().clone();
                assert!(
                    formats.iter().all(|format| format == "S24_32LE"),
                    "{formats:?}"
                );
                played
            };
            engine.send(PlaybackCommand::SetReplayGain(ReplayGainSettings::default()));
            engine.send(PlaybackCommand::LoadQueue(vec![track]));
            assert_eq!(play_through(&mut engine), samples);
            assert_eq!(engine.snapshot.replay_gain, None);

            engine.send(PlaybackCommand::SetReplayGain(settings(
                ReplayGainMode::Track,
                0.0,
                0.0,
            )));
            let gain = db_to_linear(-6.02);
            #[allow(clippy::cast_possible_truncation)]
            let scaled: Vec<i32> = samples
                .iter()
                .map(|sample| (f64::from(*sample) * gain).round() as i32)
                .collect();
            assert_eq!(play_through(&mut engine), scaled);
            assert!(
                engine.snapshots.iter().any(|snapshot| snapshot
                    .replay_gain
                    .is_some_and(|report| report.applied.source == GainSource::Track)),
                "the track's gain was reported while it played"
            );
            // The track played to its end: it reports no gain stopped.
            assert_eq!(engine.snapshot.replay_gain, None);
        }

        /// The gain tags of the files whose streams `GStreamer` sends
        /// without them, which the engine sends itself.
        mod file_gain_tags {
            use super::*;

            /// The track and album gain of the tagged files.
            const TRACK_DB: f64 = -6.02;
            const ALBUM_DB: f64 = -12.04;

            /// The `APEv2` tag with the gains, which a tagger appends to a
            /// raw AC3 or DTS file.
            fn apev2_gains() -> Vec<u8> {
                crate::raw_audio::build_test_apev2_tag(
                    &[
                        ("Title", "Tone"),
                        ("REPLAYGAIN_TRACK_GAIN", "-6.02 dB"),
                        ("REPLAYGAIN_ALBUM_GAIN", "-12.04 dB"),
                    ],
                    true,
                )
            }

            impl Fixtures {
                /// `stream`, a raw AC3 or DTS stream, as the file `name`,
                /// with the gains in an appended tag if `tagged`.
                fn raw_surround(&self, name: &str, stream: &[u8], tagged: bool) -> PathBuf {
                    let path = self.dir.join(name);
                    let tag = if tagged { apev2_gains() } else { Vec::new() };
                    std::fs::write(&path, [stream, &tag].concat()).unwrap();
                    path
                }
            }

            fn require_libav() {
                gst::init().unwrap();
                for element in ["ac3parse", "dcaparse", "avdec_dca"] {
                    assert!(
                        gst::ElementFactory::find(element).is_some(),
                        "install the GStreamer good and libav plugins: missing {element}"
                    );
                }
            }

            /// Play `lead`, without gain tags, and gaplessly after it
            /// `tagged`, with `settings` that give an untagged file 0 dB.
            /// Returns the engine and the buffers of each track that
            /// reached the output, after checking that the engine reported
            /// `tagged`'s gain `db` from `source` with its track.
            fn play_gaplessly_into(
                lead: PathBuf,
                tagged: PathBuf,
                mode: ReplayGainMode,
                source: GainSource,
                db: f64,
            ) -> (Vec<OutputBuffer>, Vec<OutputBuffer>) {
                let (mut engine, output) = start_recording(TestOutput::Fake);
                engine.send(PlaybackCommand::SetReplayGain(settings(mode, 0.0, 0.0)));
                engine.send(PlaybackCommand::LoadQueue(vec![lead, tagged.clone()]));
                engine.send(PlaybackCommand::Play);
                engine.wait_for_changes(2);
                assert_change(&engine.changes[1], &tagged, 1, Expect::Gapless);
                engine.wait_until("the tagged track's gain was not reported", |engine| {
                    engine.snapshot.replay_gain.is_some_and(|report| {
                        report.track_token == engine.changes[1].token
                            && report.applied.source == source
                            && (report.applied.gain_db - db).abs() < 1e-9
                    })
                });
                engine.wait_until("the queue did not play to its end", |engine| {
                    engine.snapshot.state == PlaybackState::Stopped
                });
                // The lead's gain was its own: 0 dB, as an untagged file's.
                for snapshot in &engine.snapshots {
                    let Some(report) = snapshot.replay_gain else {
                        continue;
                    };
                    if report.track_token == engine.changes[0].token {
                        assert_eq!(report.applied.source, GainSource::Untagged, "{report:?}");
                    }
                }
                let buffers = output.lock().unwrap().clone();
                // The tagged track's buffers start where the stream time
                // goes back.
                let switch = buffers
                    .windows(2)
                    .position(|pair| pair[1].stream_time < pair[0].stream_time)
                    .expect("the output played into the tagged track")
                    + 1;
                let (lead, tagged) = buffers.split_at(switch);
                (lead.to_vec(), tagged.to_vec())
            }

            /// Assert that the tone of the tagged track, in `tagged_times`,
            /// is the tone of the lead, in `lead_times`, at `db`.
            #[track_caller]
            fn assert_tone_at(
                (lead, tagged): (Vec<OutputBuffer>, Vec<OutputBuffer>),
                lead_times: std::ops::Range<Duration>,
                tagged_times: std::ops::Range<Duration>,
                db: f64,
            ) {
                let full = loudest_within(&lead, lead_times);
                let leveled = loudest_within(&tagged, tagged_times);
                assert!(full > 0.05, "the lead's tone peaks at {full}");
                let expected = full * db_to_linear(db);
                assert!(
                    (leveled - expected).abs() < expected * 0.02,
                    "the tagged track's tone peaks at {leveled}, not {expected}"
                );
            }

            #[test]
            fn a_wav_file_plays_at_the_gain_of_its_id3_chunk_from_its_first_sample() {
                let fixtures = Fixtures::new("replay-gain-wav-id3");
                let lead = fixtures.wav_at("lead.wav", 4_000, 48_000);
                let tagged = fixtures.wav_at("tagged.wav", 2_000, 48_000);
                write_tag(
                    &tagged,
                    TagType::Id3v2,
                    &[
                        (ItemKey::ReplayGainTrackGain, "-6.02 dB"),
                        (ItemKey::ReplayGainAlbumGain, "-12.04 dB"),
                    ],
                );
                let (lead, tagged) = play_gaplessly_into(
                    lead,
                    tagged,
                    ReplayGainMode::Album,
                    GainSource::Album,
                    ALBUM_DB,
                );
                assert_at_gain_from_the_start(&lead, 1.0);
                assert_at_gain_from_the_start(&tagged, db_to_linear(ALBUM_DB));
            }

            #[test]
            fn a_raw_ac3_file_plays_at_the_gain_of_its_apev2_tag() {
                require_libav();
                let fixtures = Fixtures::new("replay-gain-ac3-apev2");
                let stream = crate::raw_audio::TEST_AC3.repeat(2);
                let lead = fixtures.raw_surround("lead.ac3", &stream, false);
                let tagged = fixtures.raw_surround("tagged.ac3", &stream, true);
                let played = play_gaplessly_into(
                    lead,
                    tagged,
                    ReplayGainMode::Track,
                    GainSource::Track,
                    TRACK_DB,
                );
                // After the lead's fade-in, and after the decoder's start.
                assert_tone_at(
                    played,
                    millis(500)..millis(1_900),
                    millis(200)..millis(1_900),
                    TRACK_DB,
                );
            }

            #[test]
            fn a_raw_dts_file_plays_at_the_gain_of_its_apev2_tag() {
                require_libav();
                let fixtures = Fixtures::new("replay-gain-dts-apev2");
                let lead =
                    fixtures.raw_surround("lead.dts", &crate::raw_audio::TEST_DTS.repeat(6), false);
                let tagged = fixtures.raw_surround(
                    "tagged.dts",
                    &crate::raw_audio::TEST_DTS.repeat(4),
                    true,
                );
                let played = play_gaplessly_into(
                    lead,
                    tagged,
                    ReplayGainMode::Album,
                    GainSource::Album,
                    ALBUM_DB,
                );
                assert_tone_at(
                    played,
                    millis(1_000)..millis(2_800),
                    millis(200)..millis(1_800),
                    ALBUM_DB,
                );
            }
        }
    }
}
