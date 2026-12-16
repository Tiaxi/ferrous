// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, OnceLock};
use std::time::Duration;

use crossbeam_channel::{Receiver, Sender};

use crate::analysis::AnalysisCommand;
use crate::file_identity::FileVersion;

pub mod clock;
pub mod output_device;
pub use clock::{monotonic_now, MonotonicTime};
pub use output_device::{AudioDevice, AudioOutput};
pub(crate) mod play_next;
pub use play_next::PlayNextRestore;
pub mod replay_gain;
pub use replay_gain::{
    AppliedGain, GainChoice, GainSource, ReplayGainMode, ReplayGainSettings, TrackPick,
};

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum PlaybackState {
    #[default]
    Stopped,
    Playing,
    Paused,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum RepeatMode {
    #[default]
    Off,
    One,
    All,
}

/// Convert a volume level, the value shown by the slider, reported over MPRIS,
/// and saved in the settings, to the linear amplitude gain applied to audio.
///
/// The scale is cubic like `GST_STREAM_VOLUME_FORMAT_CUBIC` and the
/// PulseAudio/PipeWire mixers, so equal slider steps sound roughly equal:
/// level 0.5 is gain 0.125 (about −18 dB).
#[must_use]
pub fn volume_level_to_gain(level: f32) -> f32 {
    let level = level.clamp(0.0, 1.0);
    level * level * level
}

/// Inverse of [`volume_level_to_gain`].
#[must_use]
pub fn volume_gain_to_level(gain: f32) -> f32 {
    gain.clamp(0.0, 1.0).cbrt()
}

/// The size and modification time of a file on disk. A position saved in
/// a track still points at the same audio while these stay the same.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FileStamp {
    pub size: u64,
    /// Nanoseconds since the Unix epoch.
    pub modified_ns: u64,
}

impl FileStamp {
    /// Why the file at `path` has no stamp, for the user.
    #[must_use]
    pub fn missing_detail(path: &Path) -> String {
        match std::fs::metadata(path) {
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                "the file is gone, or its drive is not connected".to_string()
            }
            Err(error) => format!("the file cannot be read ({error})"),
            Ok(_) => "the file could not be read".to_string(),
        }
    }

    /// The stamp of the file at `path` now, or `None` when there is none or
    /// it has no modification time.
    #[must_use]
    pub fn of(path: &Path) -> Option<Self> {
        Self::from_version(FileVersion::read(path)?)
    }

    fn from_version(file: FileVersion) -> Option<Self> {
        let (seconds, nanos) = file.modified;
        Some(Self {
            size: file.len,
            modified_ns: u64::try_from(seconds)
                .ok()?
                .checked_mul(1_000_000_000)?
                .checked_add(u64::try_from(nanos).ok()?)?,
        })
    }
}

/// A level edit belongs to the source whose lanes the listener saw.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ChannelLevelChange {
    pub track_token: u64,
    /// Channel and attenuation in half-dB steps, or None to reset all levels.
    pub adjustment: Option<(u8, u8)>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ChannelPanChange {
    pub track_token: u64,
    /// Channel and pan (-100 left to 100 right), or None to center all.
    pub adjustment: Option<(u8, i8)>,
}

/// One step below -60 dB is silence.
pub const CHANNEL_SILENCE: u8 = 121;

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum MoggChannelMode {
    #[default]
    Independent,
    Automatic,
}

/// Multichannel input the converter last mixed to stereo for this play.
/// Keep the decoder's layout so a stopped layout edit takes effect too.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum StereoMix {
    #[default]
    None,
    Unpositioned(u8),
    Positioned(u8),
}

impl PlaybackSnapshot {
    /// The bridge can save a paused snapshot long after its last poll.
    /// Follow the same stream's confirmed saves without reading its path.
    pub(crate) fn recording_stamp(&self) -> Option<FileStamp> {
        #[cfg(feature = "gst")]
        if let Some(recording) = &self.recording {
            return FileStamp::from_version(recording.version()?);
        }
        self.current_file
    }

    pub(crate) fn pan_channels(&self) -> u8 {
        match self.stereo_mix {
            StereoMix::Unpositioned(count) => count,
            StereoMix::Positioned(n)
                if self.mogg_layout() == Some(MoggChannelMode::Independent) =>
            {
                n
            }
            _ => 0,
        }
    }

    fn mogg_layout(&self) -> Option<MoggChannelMode> {
        self.current
            .as_deref()
            .filter(|path| crate::mogg::is_mogg(path))
            .map(|_| self.mogg_mode)
    }

    fn set_mogg_mode(&mut self, token: u64, mode: MoggChannelMode) -> bool {
        if token == 0
            || token != self.track_token
            || !self.current.as_deref().is_some_and(crate::mogg::is_mogg)
            || self.mogg_mode == mode
        {
            return false;
        }
        self.mogg_mode = mode;
        true
    }

    fn adjust_levels(&mut self, edit: ChannelLevelChange) -> bool {
        if edit.track_token == 0 || edit.track_token != self.track_token {
            return false;
        }
        let Some((channel, attenuation)) = edit.adjustment else {
            self.channel_levels = Arc::default();
            return true;
        };
        let index = usize::from(channel);
        if index >= 64 || attenuation > CHANNEL_SILENCE {
            return false;
        }
        let mut levels = self.channel_levels.to_vec();
        levels.resize(levels.len().max(index + 1), 0);
        levels[index] = attenuation;
        while levels.last() == Some(&0) {
            levels.pop();
        }
        self.channel_levels = levels.into();
        true
    }

    #[cfg(feature = "gst")]
    fn adjust_pan(&mut self, edit: ChannelPanChange) -> bool {
        let channels = self.pan_channels();
        if edit.track_token == 0 || edit.track_token != self.track_token || channels == 0 {
            return false;
        }
        let Some((channel, pan)) = edit.adjustment else {
            self.channel_pans = Arc::default();
            return true;
        };
        if channel >= channels || !(-100..=100).contains(&pan) {
            return false;
        }
        let mut pans = self.channel_pans.to_vec();
        let index = usize::from(channel);
        pans.resize(pans.len().max(index + 1), 0);
        pans[index] = pan;
        while pans.last() == Some(&0) {
            pans.pop();
        }
        self.channel_pans = pans.into();
        true
    }

    fn set_playback_marker(&mut self, token: u64, position: Option<Duration>) {
        if token != 0
            && token == self.track_token
            && position.is_none_or(|at| self.duration.is_zero() || at <= self.duration)
        {
            self.replace_marker(position);
        }
    }

    fn replace_marker(&mut self, position: Option<Duration>) {
        self.playback_marker = position;
        self.marker_play_serial = 0;
    }

    fn begin_marker_play(&mut self, counter: &mut u64) -> Option<Duration> {
        let position = self.playback_marker?;
        if self.state == PlaybackState::Playing {
            return None;
        }
        *counter = counter.wrapping_add(1);
        self.marker_play_serial = *counter;
        Some(position)
    }

    fn enter_source(&mut self, index: usize, kind: &TrackChangeKind) {
        self.replace_marker(None);
        if matches!(kind, TrackChangeKind::Manual | TrackChangeKind::AudioTrack)
            || self.current_queue_index != Some(index)
        {
            self.stereo_mix = StereoMix::None;
            self.channel_pans = Arc::default();
            self.mogg_mode = MoggChannelMode::default();
            self.channel_levels = Arc::default();
        }
    }
}

/// Shared with the stream, whose open can still be recorded after a
/// gapless handover. Every stream, including a repeat, has its own watch.
#[cfg(feature = "gst")]
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub(crate) struct Recording {
    watch: Arc<OnceLock<Option<crate::file_identity::WatchedFile>>>,
}

#[cfg(feature = "gst")]
impl Recording {
    fn version(&self) -> Option<FileVersion> {
        self.watch.get()?.as_ref()?.current()
    }
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct PlaybackSnapshot {
    pub audio_track: u32,
    /// Source audio traversed during scrubs of this play, in either direction.
    pub scrub_travel: Duration,
    /// Nonzero while the scrub output owns the playhead.
    pub scrub_id: u64,
    /// Where the next Play starts. Scoped to this play, never saved.
    pub playback_marker: Option<Duration>,
    /// Nonzero for a Play from this marker, including its paused preroll.
    /// Snapshots can skip the transition from Paused to Playing.
    pub marker_play_serial: u64,
    /// Signed source seconds per output second at the sampled position.
    pub scrub_rate: f64,
    pub state: PlaybackState,
    /// Where the pipeline was at `position_sampled_at`, as it reported it.
    /// The engine does not smooth or extrapolate it; the UI does, once.
    pub position: Duration,
    /// When the engine read `position`, on `CLOCK_MONOTONIC`.
    pub position_sampled_at: MonotonicTime,
    /// Whether `position` advances in real time from `position_sampled_at`:
    /// the pipeline plays, and no seek or restart holds it. False while
    /// playback starts, resumes, or waits for a seek, even though `state`
    /// is already Playing.
    pub position_advancing: bool,
    pub duration: Duration,
    pub current: Option<PathBuf>,
    /// The stamp of `current`'s file when it became the current track.
    pub current_file: Option<FileStamp>,
    #[cfg(feature = "gst")]
    pub(crate) recording: Option<Recording>,
    pub current_queue_index: Option<usize>,
    pub current_bitrate_kbps: Option<u32>,
    /// Volume level requested by the user; see [`volume_level_to_gain`].
    pub volume: f32,
    pub repeat_mode: RepeatMode,
    pub shuffle_enabled: bool,
    /// Stop at this play's end, leaving the queue cursor and marks intact.
    pub stop_after_current: bool,
    /// The channels of the current stream that are muted. Solos do not
    /// change this; a channel left out by a solo is silent without being
    /// muted.
    pub muted_channels_mask: u64,
    /// The channels of the current stream that are soloed.
    pub soloed_channels_mask: u64,
    /// Per-source attenuation in half-dB steps. Missing entries are unity.
    pub channel_levels: Arc<[u8]>,
    pub stereo_mix: StereoMix,
    /// Retained while the same recording is routed as surround.
    pub channel_pans: Arc<[i8]>,
    pub mogg_mode: MoggChannelMode,
    /// `track_token` of the `TrackChanged` event that made `current`
    /// current, or 0 before any. It changes on every track change, also
    /// when the same file plays again.
    pub track_token: u64,
    /// Serial of the last [`PlaybackCommand::Seek`] the engine is done
    /// with: applied, refused because nothing plays, failed, or superseded
    /// by a newer seek or a track change. The engine numbers seeks from 1
    /// in the order it receives them. Until this reaches the serial of a
    /// seek, `position` describes playback before that seek.
    pub seek_serial: u64,
    /// Serial of the last seek that the pipeline applied, or 0. The first
    /// snapshot with a new value carries where that seek landed in
    /// `position`, and follows its [`PlaybackEvent::Seeked`].
    pub seek_landed_serial: u64,
    /// The `ReplayGain` that the output applies to the current track, once
    /// its audio plays; `None` while `ReplayGain` is off, and before the
    /// output plays the current track's stream.
    pub replay_gain: Option<ReplayGainReport>,
    /// The queue rows marked to play next, in the order they play.
    pub play_next: Arc<[usize]>,
    /// How many commands that edit the queue's rows or marks, see
    /// [`PlaybackCommand::edits_queue`], the engine has applied. Rows in a
    /// snapshot from before all those sent were applied may be stale.
    pub queue_commands: u64,
}

/// The `ReplayGain` that the output applies to a track.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ReplayGainReport {
    pub applied: AppliedGain,
    /// `track_token` of the track it is applied to.
    pub track_token: u64,
}

/// New paths of renamed files, keyed by their old paths.
pub type PathRenames = HashMap<PathBuf, PathBuf>;

/// The gesture id keeps a late release from ending a newer drag.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum ScrubCommand {
    Begin {
        id: u64,
        track_token: u64,
        origin: Duration,
        rate: f64,
    },
    Rate {
        id: u64,
        rate: f64,
    },
    End {
        id: u64,
    },
}

#[derive(Debug, Clone)]
pub enum PlaybackCommand {
    SelectAudioTrack {
        track_token: u64,
        number: u32,
    },
    SetPlaybackMarker {
        track_token: u64,
        position: Option<Duration>,
    },
    TogglePlayPause,
    Scrub(ScrubCommand),
    /// Replace the queue with `paths` and open its first row from its
    /// start, keeping the playback state: a stopped player stays stopped
    /// and a paused one paused.
    LoadQueue(Vec<PathBuf>),
    /// Replace the queue with `paths` and open row `current` from its
    /// start, keeping the playback state as [`Self::LoadQueue`] does: one
    /// track change, as a restored session needs. A row past the last
    /// opens the first.
    LoadQueueAt {
        paths: Vec<PathBuf>,
        current: usize,
    },
    /// Replace the queue with `paths` and play its first row from its
    /// start, whatever the playback state was: one track change, whose
    /// snapshot already plays.
    PlayQueue(Vec<PathBuf>),
    AddToQueue(Vec<PathBuf>),
    /// Replace the paths of renamed files in place. The queue order, current
    /// track, position, and playback state stay the same, and the current
    /// track keeps playing from the file it has open. A track whose old path
    /// the engine opened after the rename, finding another file or none, is
    /// started again from its new path. The engine answers with
    /// [`PlaybackEvent::PathsRemapped`].
    RemapPaths(Arc<PathRenames>),
    /// Replace the queue with `paths`, as an undo of a queue change does.
    /// When the track the engine has open, playing, paused or stopped, is
    /// in `paths`, it stays open undisturbed: at its own row moved past the
    /// rows put back, when `play_next` puts rows back and that row holds
    /// it; otherwise at row `current` when that is its path, otherwise at
    /// its first row. Otherwise playback stops and
    /// row `current` becomes the current track, stopped at its start. The
    /// engine never starts playback for this command.
    /// `play_next` says which rows are marked to play next then.
    RestoreQueue {
        paths: Vec<PathBuf>,
        current: usize,
        play_next: PlayNextRestore,
    },
    RemoveAt(usize),
    RemoveMany(Vec<usize>),
    MoveQueue {
        from: usize,
        to: usize,
    },
    /// Put the rows in this order, which names for each new row the row it
    /// was before. The committed track stays open and keeps its row's
    /// identity; staged successors stay while they still follow it. An
    /// order that does not name every row once is ignored.
    ReorderQueue(Vec<usize>),
    /// Insert `paths` before row `at`, or after the last row when `at` is
    /// past it. The committed track stays open.
    InsertIntoQueue {
        at: usize,
        paths: Vec<PathBuf>,
    },
    ClearQueue,
    /// Mark the rows to play next, after the rows marked already, in the
    /// queue's order; when every one of them is marked, unmark them. The
    /// first marked row is the natural successor and Next's target, also
    /// with shuffle or Repeat-One on, and leaves the list when it becomes
    /// the current track. A staged successor that no longer follows is
    /// dropped.
    TogglePlayNext(Vec<usize>),
    /// Mark these rows to play next, in this order, in place of the marks,
    /// as a restored session does; none to clear the marks.
    SetPlayNext(Vec<usize>),
    /// Append `paths` marked to play next, after the rows marked already, as
    /// one edit: no track starts between the append and the marks, so the
    /// first added row never plays before it is marked. A staged successor
    /// that no longer follows is dropped.
    AddToQueuePlayNext(Vec<PathBuf>),
    /// Make row `idx` the current track, from its start, keeping the
    /// playback state: a stopped player stays stopped and a paused one
    /// paused.
    PlayAt(usize),
    /// Play row `idx` from its start, whatever the playback state was: one
    /// track change, whose snapshot already plays.
    StartAt(usize),
    /// Play row `idx` from its start, as [`Self::StartAt`] does, as a jump
    /// to a track found in the queue: with shuffle on, the row counts as
    /// played for the shuffle's round, which goes on, and Previous goes
    /// back to the track that was current.
    JumpTo(usize),
    /// Move to the next track. A burst of Next and Previous presses moves
    /// once per press and starts only the track it ends on.
    Next,
    Previous,
    Play,
    Pause,
    Stop,
    /// Seek in the current track. Ignored while stopped. A burst of seeks
    /// lands only at the last target.
    Seek(Duration),
    /// Open the current track, which is stopped, paused at `position`, as
    /// a restored session does; the position is applied like a seek but
    /// takes no seek serial. Ignored unless the current track is stopped
    /// and its file still has the stamp `expected`: a file that changed
    /// since may not have the same audio there, so it stays stopped at its
    /// start.
    Cue {
        position: Duration,
        expected: FileStamp,
    },
    SetVolume(f32),
    SetAudioOutput(AudioOutput),
    /// Level tracks with their `ReplayGain` tags, from the next buffer the
    /// output plays. Apart from the volume, which stays the user's.
    SetReplayGain(ReplayGainSettings),
    SetRepeatMode(RepeatMode),
    SetShuffle(bool),
    /// Only for the track the listener was hearing when they asked.
    SetStopAfterCurrent {
        track_token: u64,
        enabled: bool,
    },
    /// Mute or unmute a channel.
    ToggleChannelMute(u8),
    ChannelLevels(ChannelLevelChange),
    ChannelPans(ChannelPanChange),
    SetMoggMode {
        track_token: u64,
        mode: MoggChannelMode,
    },
    /// Add a channel to the soloed channels, or remove it.
    SoloChannel(u8),
    Poll,
}

impl PlaybackCommand {
    /// These commands act on the play that owns the scrub. Stop and track
    /// replacement instead tear it down with the rest of the play.
    fn interrupts_scrub(&self) -> bool {
        matches!(
            self,
            Self::Play
                | Self::TogglePlayPause
                | Self::Pause
                | Self::Seek(_)
                | Self::Next
                | Self::Previous
        )
    }

    /// Whether the command edits the queue's rows or the rows marked to
    /// play next, which [`PlaybackSnapshot::queue_commands`] counts.
    #[must_use]
    pub fn edits_queue(&self) -> bool {
        matches!(
            self,
            Self::LoadQueue(_)
                | Self::LoadQueueAt { .. }
                | Self::PlayQueue(_)
                | Self::AddToQueue(_)
                | Self::AddToQueuePlayNext(_)
                | Self::RestoreQueue { .. }
                | Self::RemoveAt(_)
                | Self::RemoveMany(_)
                | Self::MoveQueue { .. }
                | Self::ReorderQueue(_)
                | Self::InsertIntoQueue { .. }
                | Self::ClearQueue
                | Self::TogglePlayNext(_)
                | Self::SetPlayNext(_)
        )
    }
}

#[derive(Debug, Clone)]
pub enum TrackChangeKind {
    AudioTrack,
    Manual,
    /// Same-format gapless: decoder reused, audio stream is continuous.
    Gapless,
    /// Cross-format or EOS-based: pipeline was restarted.
    Natural,
}

#[derive(Debug, Clone)]
pub enum PlaybackEvent {
    AudioDevices(Arc<[AudioDevice]>),
    Snapshot(PlaybackSnapshot),
    /// The engine changed track. `snapshot` is its playback once the change
    /// is applied, in place of a separate [`PlaybackEvent::Snapshot`], so
    /// the change and the state it plays in arrive as one.
    TrackChanged {
        path: PathBuf,
        queue_index: usize,
        kind: TrackChangeKind,
        track_token: u64,
        snapshot: PlaybackSnapshot,
    },
    /// A seek was applied; `position` is where it landed. Seeks that are
    /// refused, fail, or are superseded before they land send none. A
    /// [`PlaybackCommand::Cue`] that lands sends one too.
    Seeked {
        position: Duration,
    },
    /// The engine applied a [`PlaybackCommand::RemapPaths`]. Events sent
    /// before this one may still carry the old paths; later ones do not.
    PathsRemapped,
    /// The volume was changed outside the app, on the output's stream, such
    /// as with Plasma's per-app volume slider, and is now `level` (see
    /// [`volume_level_to_gain`]); a mute there shows as 0. The engine took
    /// it as the user's volume after `set_volume_commands`
    /// [`PlaybackCommand::SetVolume`] commands; a later one replaces it.
    OutsideVolume {
        level: f32,
        set_volume_commands: u64,
    },
    /// A track could not be played, or the engine cannot play at all.
    Error(PlaybackError),
}

#[cfg(test)]
impl PlaybackEvent {
    /// The engine's change to `path` at row `queue_index`, sent with
    /// `playback` moved to that track as its snapshot.
    pub(crate) fn track_change(
        path: PathBuf,
        queue_index: usize,
        kind: TrackChangeKind,
        track_token: u64,
        playback: &PlaybackSnapshot,
    ) -> Self {
        Self::TrackChanged {
            snapshot: PlaybackSnapshot {
                current: Some(path.clone()),
                current_queue_index: Some(queue_index),
                track_token,
                ..playback.clone()
            },
            path,
            queue_index,
            kind,
            track_token,
        }
    }
}

/// What playback did after an error.
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
#[serde(tag = "code", content = "count", rename_all = "camelCase")]
pub enum PlaybackErrorOutcome {
    /// Playback goes on without the failed track.
    Skipped,
    /// Playback stopped because no other track is left to play.
    Stopped,
    /// Playback stopped because this many tracks failed in a row.
    StoppedAfterFailures(u32),
    /// The engine is not running, so no command is carried out.
    EngineUnavailable,
    /// Playback went on, but the file has not been closed since playback
    /// stopped reading it, behind a read or in a close that has not
    /// returned, so it stays open.
    NotReleased,
    /// A [`PlaybackCommand::Cue`] found no file to open, so the track stays
    /// stopped at its start.
    NotResumed,
    ScrubFailed,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PlaybackError {
    /// The track that failed, if a track failed.
    pub path: Option<PathBuf>,
    /// What went wrong, such as the `GStreamer` error or the missing codec.
    pub detail: String,
    pub outcome: PlaybackErrorOutcome,
}

impl PlaybackError {
    /// The message shown to the user: for a track that failed, what failed
    /// and what playback did then, with why it failed apart from it, in
    /// [`Self::reason`].
    #[must_use]
    pub fn message(&self) -> String {
        let detail = self.detail.trim().trim_end_matches('.');
        let failure = || match self.path.as_deref().and_then(std::path::Path::file_name) {
            Some(name) => format!("Couldn't play \u{201c}{}\u{201d}", name.to_string_lossy()),
            None => "Playback failed".to_string(),
        };
        match self.outcome {
            PlaybackErrorOutcome::Skipped => format!("{}; skipped it.", failure()),
            PlaybackErrorOutcome::Stopped => format!("{}; playback stopped.", failure()),
            PlaybackErrorOutcome::StoppedAfterFailures(count) => format!(
                "{}; playback stopped after {count} tracks in a row failed.",
                failure()
            ),
            PlaybackErrorOutcome::EngineUnavailable => "Playback is unavailable.".to_string(),
            PlaybackErrorOutcome::ScrubFailed => "Couldn’t scrub this track.".into(),
            PlaybackErrorOutcome::NotResumed => match self.path.as_deref() {
                // The whole path, which names the drive that may be gone.
                Some(path) => format!(
                    "Couldn't resume \u{201c}{}\u{201d} where it was left: {detail}.",
                    path.display()
                ),
                None => format!("Couldn't resume the last track where it was left: {detail}."),
            },
            // The whole path, which names the drive or share that hangs.
            PlaybackErrorOutcome::NotReleased => match self.path.as_deref() {
                Some(path) => format!(
                    "Can't release \u{201c}{}\u{201d}: {detail}.",
                    path.display()
                ),
                None => format!("Can't release a file: {detail}."),
            },
        }
    }

    /// Why a track failed, such as "Resource not found", when the message
    /// leaves it out; empty for the other outcomes, whose messages give it.
    /// Recent Issues shows it under the message, and the queue and the
    /// library tell it on the file's rows, without what playback did then,
    /// which is stale once another track plays.
    #[must_use]
    pub fn reason(&self) -> &str {
        match self.outcome {
            PlaybackErrorOutcome::Skipped
            | PlaybackErrorOutcome::Stopped
            | PlaybackErrorOutcome::ScrubFailed
            | PlaybackErrorOutcome::EngineUnavailable
            | PlaybackErrorOutcome::StoppedAfterFailures(_) => {
                self.detail.trim().trim_end_matches('.')
            }
            PlaybackErrorOutcome::NotReleased | PlaybackErrorOutcome::NotResumed => "",
        }
    }
}

/// Rename `path` if `renames` lists it. Returns whether it changed.
pub(crate) fn remap_path(path: &mut PathBuf, renames: &PathRenames) -> bool {
    match renames.get(path) {
        Some(new_path) if new_path != path => {
            path.clone_from(new_path);
            true
        }
        _ => false,
    }
}

/// For a reorder of `len` rows into `order`, which names for each new row
/// the row it was before, the new row of each old row. `None` unless
/// `order` names every row exactly once.
pub(crate) fn reorder_positions(order: &[usize], len: usize) -> Option<Vec<usize>> {
    if order.len() != len {
        return None;
    }
    let mut positions = vec![usize::MAX; len];
    for (position, index) in order.iter().enumerate() {
        let slot = positions.get_mut(*index)?;
        if *slot != usize::MAX {
            return None;
        }
        *slot = position;
    }
    Some(positions)
}

/// Remove a batch in one retain pass and remap the current/selected index.
pub(crate) fn remove_queue_indices<T>(
    queue: &mut Vec<T>,
    current: Option<usize>,
    indices: &[usize],
) -> Option<usize> {
    let mut removed: Vec<usize> = indices
        .iter()
        .copied()
        .filter(|index| *index < queue.len())
        .collect();
    removed.sort_unstable();
    removed.dedup();
    if removed.is_empty() {
        return current;
    }
    let next = current
        .map(|index| index.saturating_sub(removed.partition_point(|removed| *removed < index)));
    let mut index = 0;
    let mut cursor = 0;
    queue.retain(|_| {
        let keep = removed.get(cursor) != Some(&index);
        if !keep {
            cursor += 1;
        }
        index += 1;
        keep
    });
    next.filter(|_| !queue.is_empty())
        .map(|index| index.min(queue.len() - 1))
}

pub struct PlaybackEngine {
    tx: Sender<PlaybackCommand>,
    /// Reports commands that cannot reach the engine.
    event_tx: Sender<PlaybackEvent>,
    /// Why the engine stopped, if it failed to start.
    failure: Arc<OnceLock<String>>,
    /// What the engine left behind when it stopped.
    exit: Receiver<EngineExit>,
    /// The commands sent that [`PlaybackSnapshot::queue_commands`] counts.
    queue_commands_sent: AtomicU64,
}

/// What a playback engine that stopped left behind.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub(crate) struct EngineExit {
    /// Files that were not closed yet, behind a read or in a close that
    /// had not returned, so they stay open.
    pub(crate) unreleased: Vec<PathBuf>,
}

/// How a playback engine stopped; see [`PlaybackEngine::shutdown`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PlaybackShutdown {
    Stopped,
    /// The engine stopped, but reads of these files had not returned.
    Unreleased(Vec<PathBuf>),
    /// The engine did not confirm that it stopped in time.
    Unconfirmed(Duration),
}

impl PlaybackShutdown {
    /// What to tell the user about a shutdown that did not stop cleanly.
    #[must_use]
    pub fn problem(&self) -> Option<String> {
        match self {
            Self::Stopped => None,
            Self::Unreleased(paths) => Some(format!(
                "Couldn't release {} before quitting: reading or closing it had not finished, so \
                 its drive or network share may not be responding.",
                paths
                    .iter()
                    .map(|path| format!("\u{201c}{}\u{201d}", path.display()))
                    .collect::<Vec<_>>()
                    .join(", ")
            )),
            Self::Unconfirmed(timeout) => Some(format!(
                "Playback did not confirm that it stopped within {:.1} s.",
                timeout.as_secs_f64()
            )),
        }
    }
}

/// A queued request can arrive after a stop or after the next stream
/// started, even when both streams play the same file.
fn set_stop_after_current(
    queue: &mut queue::GaplessQueue,
    snapshot: &mut PlaybackSnapshot,
    track_token: u64,
    enabled: bool,
) -> Option<queue::CancelledAdvance> {
    if snapshot.state == PlaybackState::Stopped
        || snapshot.track_token != track_token
        || snapshot.current.is_none()
    {
        return None;
    }
    snapshot.stop_after_current = enabled;
    queue.set_stop_after_current(enabled)
}

fn stop_snapshot_at_terminal_eos(snapshot: &mut PlaybackSnapshot, now: MonotonicTime) {
    snapshot.state = PlaybackState::Stopped;
    snapshot.position = Duration::ZERO;
    snapshot.position_sampled_at = now;
    snapshot.position_advancing = false;
    snapshot.current_bitrate_kbps = None;
}

impl PlaybackEngine {
    #[must_use]
    pub fn new(analysis_tx: Sender<AnalysisCommand>) -> (Self, Receiver<PlaybackEvent>) {
        Self::spawn(|event_tx, failure, exit_tx| {
            backend::spawn_engine(analysis_tx, event_tx, failure, exit_tx)
        })
    }

    /// Start an engine with `start`, which receives the event sender, the
    /// slot for a start failure, and the sender for what the engine leaves
    /// behind when it stops, and returns the command sender.
    fn spawn(
        start: impl FnOnce(
            Sender<PlaybackEvent>,
            &Arc<OnceLock<String>>,
            Sender<EngineExit>,
        ) -> Sender<PlaybackCommand>,
    ) -> (Self, Receiver<PlaybackEvent>) {
        let (event_tx, event_rx) = crossbeam_channel::unbounded();
        let failure = Arc::new(OnceLock::new());
        let (exit_tx, exit) = crossbeam_channel::bounded(1);
        let tx = start(event_tx.clone(), &failure, exit_tx);
        (
            Self {
                tx,
                event_tx,
                failure,
                exit,
                queue_commands_sent: AtomicU64::new(0),
            },
            event_rx,
        )
    }

    /// Stop the engine, and wait up to `timeout` for it to tell what it
    /// left behind. Commands sent later are reported as failed.
    pub fn shutdown(&mut self, timeout: Duration) -> PlaybackShutdown {
        // The engine stops once its commands end.
        self.tx = crossbeam_channel::unbounded().0;
        match self.exit.recv_timeout(timeout) {
            Ok(exit) if !exit.unreleased.is_empty() => {
                PlaybackShutdown::Unreleased(exit.unreleased)
            }
            // An engine that could not start, or has stopped already, left
            // nothing behind.
            Ok(_) | Err(crossbeam_channel::RecvTimeoutError::Disconnected) => {
                PlaybackShutdown::Stopped
            }
            Err(crossbeam_channel::RecvTimeoutError::Timeout) => {
                PlaybackShutdown::Unconfirmed(timeout)
            }
        }
    }

    /// Send `cmd` to the engine. When the engine is not running, report an
    /// [`PlaybackErrorOutcome::EngineUnavailable`] error instead, except
    /// for the bridge's own polls.
    pub fn command(&self, cmd: PlaybackCommand) {
        if cmd.edits_queue() {
            self.queue_commands_sent.fetch_add(1, Ordering::Relaxed);
        }
        let Err(crossbeam_channel::SendError(cmd)) = self.tx.send(cmd) else {
            return;
        };
        if matches!(cmd, PlaybackCommand::Poll) {
            return;
        }
        let detail = self
            .failure
            .get()
            .cloned()
            .unwrap_or_else(|| "the playback engine has stopped".to_string());
        let _ = self.event_tx.send(PlaybackEvent::Error(PlaybackError {
            path: None,
            detail,
            outcome: PlaybackErrorOutcome::EngineUnavailable,
        }));
    }

    /// How many commands that [`PlaybackSnapshot::queue_commands`] counts
    /// were sent. A snapshot that counts fewer was made before the engine
    /// applied them all.
    #[must_use]
    pub fn queue_commands_sent(&self) -> u64 {
        self.queue_commands_sent.load(Ordering::Relaxed)
    }

    /// An engine that plays to no audio device: the `GStreamer` backend's
    /// to a fake sink that keeps the playback clock, or the mock.
    #[cfg(test)]
    #[must_use]
    pub(crate) fn on_test_output(
        analysis_tx: Sender<AnalysisCommand>,
    ) -> (Self, Receiver<PlaybackEvent>) {
        Self::spawn(|event_tx, failure, exit_tx| {
            backend::spawn_engine_on_test_output(analysis_tx, event_tx, failure, exit_tx)
        })
    }

    /// An engine whose commands go to `tx` instead of a backend.
    #[cfg(test)]
    pub(crate) fn from_command_sender(tx: Sender<PlaybackCommand>) -> Self {
        Self {
            tx,
            event_tx: crossbeam_channel::unbounded().0,
            failure: Arc::new(OnceLock::new()),
            exit: crossbeam_channel::never(),
            queue_commands_sent: AtomicU64::new(0),
        }
    }
}

#[cfg(test)]
mod shared_tests {
    use std::path::PathBuf;
    use std::time::Duration;

    use super::{
        remove_queue_indices, stop_snapshot_at_terminal_eos, volume_gain_to_level,
        volume_level_to_gain, EngineExit, MonotonicTime, PlaybackCommand, PlaybackEngine,
        PlaybackError, PlaybackErrorOutcome, PlaybackEvent, PlaybackShutdown, PlaybackSnapshot,
        PlaybackState,
    };

    #[test]
    fn playback_errors_name_the_track_and_what_playback_did() {
        let failed = |path: Option<&str>, detail: &str, outcome| PlaybackError {
            path: path.map(PathBuf::from),
            detail: detail.to_string(),
            outcome,
        };
        let error =
            |path: Option<&str>, detail: &str, outcome| failed(path, detail, outcome).message();
        // A track that failed: what failed and what playback did then, with
        // why it failed apart, for the file's rows, where what playback did
        // is stale once another track plays.
        let skipped = failed(
            Some("/music/b.flac"),
            "Resource not found.",
            PlaybackErrorOutcome::Skipped,
        );
        assert_eq!(
            skipped.message(),
            "Couldn't play \u{201c}b.flac\u{201d}; skipped it."
        );
        assert_eq!(skipped.reason(), "Resource not found");
        let stopped = failed(
            Some("/music/b.flac"),
            " missing GStreamer plugin: FLAC decoder ",
            PlaybackErrorOutcome::Stopped,
        );
        assert_eq!(
            stopped.message(),
            "Couldn't play \u{201c}b.flac\u{201d}; playback stopped."
        );
        assert_eq!(stopped.reason(), "missing GStreamer plugin: FLAC decoder");
        let in_a_row = failed(
            None,
            "decoder failed",
            PlaybackErrorOutcome::StoppedAfterFailures(5),
        );
        assert_eq!(
            in_a_row.message(),
            "Playback failed; playback stopped after 5 tracks in a row failed."
        );
        assert_eq!(in_a_row.reason(), "decoder failed");
        let unavailable = failed(
            None,
            "no audio output",
            PlaybackErrorOutcome::EngineUnavailable,
        );
        assert_eq!(unavailable.reason(), "no audio output");
        assert_eq!(unavailable.message(), "Playback is unavailable.");
        assert_eq!(
            error(
                Some("/mnt/share/b.flac"),
                "reading or closing it has not finished for 15 s",
                PlaybackErrorOutcome::NotReleased
            ),
            "Can't release \u{201c}/mnt/share/b.flac\u{201d}: reading or closing it has not \
             finished for 15 s."
        );
        assert_eq!(
            error(
                Some("/media/usb/b.flac"),
                "the file is gone, or its drive is not connected",
                PlaybackErrorOutcome::NotResumed
            ),
            "Couldn't resume \u{201c}/media/usb/b.flac\u{201d} where it was left: the file is \
             gone, or its drive is not connected."
        );
    }

    #[test]
    fn shutdowns_that_left_files_open_or_were_not_confirmed_are_problems() {
        assert_eq!(PlaybackShutdown::Stopped.problem(), None);
        assert_eq!(
            PlaybackShutdown::Unreleased(vec![
                PathBuf::from("/mnt/share/a.flac"),
                PathBuf::from("/mnt/share/b.flac")
            ])
            .problem()
            .as_deref(),
            Some(
                "Couldn't release \u{201c}/mnt/share/a.flac\u{201d}, \u{201c}/mnt/share/b.flac\u{201d} \
                 before quitting: reading or closing it had not finished, so its drive or network \
                 share may not be responding."
            )
        );
        assert_eq!(
            PlaybackShutdown::Unconfirmed(Duration::from_millis(500))
                .problem()
                .as_deref(),
            Some("Playback did not confirm that it stopped within 0.5 s.")
        );
    }

    #[test]
    fn shutdown_reports_what_the_engine_left_behind() {
        let (mut engine, _events) = PlaybackEngine::spawn(|_, _, exit_tx| {
            let (tx, commands) = crossbeam_channel::unbounded::<PlaybackCommand>();
            std::thread::spawn(move || {
                while commands.recv().is_ok() {}
                let _ = exit_tx.send(EngineExit {
                    unreleased: vec![PathBuf::from("/mnt/share/a.flac")],
                });
            });
            tx
        });
        assert_eq!(
            engine.shutdown(Duration::from_secs(10)),
            PlaybackShutdown::Unreleased(vec![PathBuf::from("/mnt/share/a.flac")])
        );

        // An engine that does not stop in time.
        let mut running = None;
        let (mut engine, _events) = PlaybackEngine::spawn(|_, _, exit_tx| {
            running = Some(exit_tx);
            crossbeam_channel::unbounded().0
        });
        assert_eq!(
            engine.shutdown(Duration::from_millis(10)),
            PlaybackShutdown::Unconfirmed(Duration::from_millis(10))
        );
        drop(running);

        // An engine that could not start left nothing behind.
        let (mut engine, _events) =
            PlaybackEngine::spawn(|_, _, _| crossbeam_channel::unbounded().0);
        assert_eq!(
            engine.shutdown(Duration::from_secs(10)),
            PlaybackShutdown::Stopped
        );
    }

    #[test]
    fn commands_to_a_stopped_engine_report_it() {
        let (engine, events) = PlaybackEngine::spawn(|_, failure, _| {
            failure.set("no audio output".to_string()).unwrap();
            // The engine is gone: nothing receives its commands.
            crossbeam_channel::unbounded().0
        });
        engine.command(PlaybackCommand::Poll);
        assert!(events.try_recv().is_err(), "polls are not reported");
        engine.command(PlaybackCommand::Next);
        match events.try_recv() {
            Ok(PlaybackEvent::Error(error)) => {
                assert_eq!(error.outcome, PlaybackErrorOutcome::EngineUnavailable);
                assert_eq!(error.detail, "no audio output");
            }
            other => panic!("expected the engine failure, got {other:?}"),
        }

        let (engine, events) = PlaybackEngine::spawn(|_, _, _| crossbeam_channel::unbounded().0);
        engine.command(PlaybackCommand::Play);
        assert!(matches!(
            events.try_recv(),
            Ok(PlaybackEvent::Error(PlaybackError { detail, .. }))
                if detail == "the playback engine has stopped"
        ));
    }

    #[test]
    fn volume_levels_map_to_cubic_gain_and_back() {
        assert!((volume_level_to_gain(0.5) - 0.125).abs() < 1e-6);
        assert!(volume_level_to_gain(0.0).abs() < f32::EPSILON);
        assert!((volume_level_to_gain(1.0) - 1.0).abs() < f32::EPSILON);
        assert!((volume_level_to_gain(1.7) - 1.0).abs() < f32::EPSILON);
        assert!(volume_level_to_gain(-0.2).abs() < f32::EPSILON);
        let half_level_db = 20.0 * volume_level_to_gain(0.5).log10();
        assert!((half_level_db + 18.06).abs() < 0.01, "{half_level_db}");
        for level in [0.0_f32, 0.05, 0.25, 0.5, 0.8, 1.0] {
            let roundtrip = volume_gain_to_level(volume_level_to_gain(level));
            assert!((roundtrip - level).abs() < 1e-5, "{level} -> {roundtrip}");
        }
    }

    #[test]
    fn batched_removal_remaps_surviving_removed_and_last_current_tracks() {
        for current in 0..6 {
            let mut queue: Vec<_> = (0..6).collect();
            let actual = remove_queue_indices(&mut queue, Some(current), &[1, 4, 5, 5, 999]);
            assert_eq!(queue, vec![0, 2, 3]);
            assert_eq!(actual, Some([0, 1, 1, 2, 2, 2][current]));
        }
        let mut queue = vec![0, 1];
        assert_eq!(remove_queue_indices(&mut queue, Some(1), &[0, 1]), None);
        assert!(queue.is_empty());
    }

    #[test]
    fn muted_channels_mask_defaults_to_zero() {
        let snapshot = PlaybackSnapshot::default();
        assert_eq!(snapshot.muted_channels_mask, 0);
    }

    #[test]
    fn terminal_eos_stop_preserves_current_track_context_for_replay() {
        let track = PathBuf::from("/tmp/final.flac");
        let mut snapshot = PlaybackSnapshot {
            state: PlaybackState::Playing,
            position: Duration::from_secs(271),
            duration: Duration::from_secs(272),
            current: Some(track.clone()),
            current_queue_index: Some(9),
            current_bitrate_kbps: Some(1056),
            volume: 1.0,
            position_sampled_at: MonotonicTime::from_nanos(5),
            position_advancing: true,
            ..PlaybackSnapshot::default()
        };

        stop_snapshot_at_terminal_eos(&mut snapshot, MonotonicTime::from_nanos(9));

        assert_eq!(snapshot.state, PlaybackState::Stopped);
        assert_eq!(snapshot.position, Duration::ZERO);
        assert_eq!(snapshot.position_sampled_at, MonotonicTime::from_nanos(9));
        assert!(!snapshot.position_advancing);
        assert_eq!(snapshot.duration, Duration::from_secs(272));
        assert_eq!(snapshot.current.as_ref(), Some(&track));
        assert_eq!(snapshot.current_queue_index, Some(9));
        assert_eq!(snapshot.current_bitrate_kbps, None);
    }
}

#[cfg(all(test, not(feature = "gst")))]
mod tests {
    use std::cell::Cell;
    use std::path::PathBuf;
    use std::rc::Rc;
    use std::time::{Duration, Instant};

    use crossbeam_channel::unbounded;

    use super::backend::ManualClock;
    use super::{PlaybackCommand, PlaybackEngine, PlaybackEvent, PlaybackState, TrackChangeKind};

    /// The test's end of an engine. It counts the commands it sends: the
    /// mock answers every command with a snapshot, after the command's other
    /// events, so [`TestEvents`] can wait for the answer to the last one
    /// rather than for a quiet period that a busy machine can outlast.
    struct TestEngine {
        engine: PlaybackEngine,
        unanswered: Rc<Cell<usize>>,
    }

    impl TestEngine {
        fn command(&self, command: PlaybackCommand) {
            self.unanswered.set(self.unanswered.get() + 1);
            self.engine.command(command);
        }
    }

    /// The events of a [`TestEngine`].
    struct TestEvents {
        rx: crossbeam_channel::Receiver<PlaybackEvent>,
        unanswered: Rc<Cell<usize>>,
    }

    impl TestEvents {
        fn recv_timeout(
            &self,
            timeout: Duration,
        ) -> Result<PlaybackEvent, crossbeam_channel::RecvTimeoutError> {
            let event = self.rx.recv_timeout(timeout)?;
            if matches!(
                event,
                PlaybackEvent::Snapshot(_) | PlaybackEvent::TrackChanged { .. }
            ) {
                self.unanswered.set(self.unanswered.get().saturating_sub(1));
            }
            Ok(event)
        }

        /// The events up to the answer to the last command sent.
        fn until_answered(&self) -> Vec<PlaybackEvent> {
            let mut events = Vec::new();
            while self.unanswered.get() > 0 {
                events.push(
                    self.recv_timeout(Duration::from_secs(10))
                        .expect("the engine answers every command"),
                );
            }
            events
        }
    }

    fn test_engine(
        (engine, rx): (PlaybackEngine, crossbeam_channel::Receiver<PlaybackEvent>),
    ) -> (TestEngine, TestEvents) {
        let unanswered = Rc::new(Cell::new(0));
        (
            TestEngine {
                engine,
                unanswered: Rc::clone(&unanswered),
            },
            TestEvents { rx, unanswered },
        )
    }

    /// The snapshot that answers the last command sent.
    fn recv_snapshot(rx: &TestEvents) -> Option<super::PlaybackSnapshot> {
        rx.until_answered()
            .into_iter()
            .rev()
            .find_map(|event| match event {
                PlaybackEvent::Snapshot(snapshot)
                | PlaybackEvent::TrackChanged { snapshot, .. } => Some(snapshot),
                _ => None,
            })
    }

    fn recv_seeked_event(rx: &TestEvents, timeout: Duration) -> Option<Duration> {
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            if let Ok(PlaybackEvent::Seeked { position }) =
                rx.recv_timeout(Duration::from_millis(10))
            {
                return Some(position);
            }
        }
        None
    }

    fn make_test_engine() -> (TestEngine, TestEvents) {
        let (analysis_tx, _) = unbounded();
        test_engine(PlaybackEngine::new(analysis_tx))
    }

    /// An engine whose simulated time passes only when the test advances
    /// the returned clock.
    fn make_clocked_engine() -> (TestEngine, TestEvents, ManualClock) {
        let (analysis_tx, _) = unbounded();
        let clock = ManualClock::new();
        let (engine, rx) = test_engine(PlaybackEngine::spawn(|event_tx, _failure, exit_tx| {
            super::backend::spawn_engine_with_clock(analysis_tx, event_tx, exit_tx, &clock)
        }));
        (engine, rx, clock)
    }

    #[test]
    fn scrubbing_counts_distance_while_held_and_parks_without_changing_tracks() {
        use super::ScrubCommand;
        let (engine, rx, clock) = make_clocked_engine();
        engine.command(PlaybackCommand::LoadQueue(vec![PathBuf::from(
            "/fixture/a.wav",
        )]));
        let loaded = recv_snapshot(&rx).unwrap();
        engine.command(PlaybackCommand::Scrub(ScrubCommand::Begin {
            id: 8,
            track_token: loaded.track_token,
            origin: Duration::from_secs(30),
            rate: 0.2,
        }));
        let started = recv_snapshot(&rx).unwrap();
        assert_eq!(started.scrub_travel, Duration::ZERO);
        clock.advance(Duration::from_secs(25));
        engine.command(PlaybackCommand::Scrub(ScrubCommand::Rate {
            id: 8,
            rate: -0.5,
        }));
        let forward = recv_snapshot(&rx).unwrap();
        assert_eq!(forward.position, Duration::from_secs(35));
        clock.advance(Duration::from_secs(10));
        engine.command(PlaybackCommand::Scrub(ScrubCommand::End { id: 8 }));
        let parked = recv_snapshot(&rx).unwrap();
        assert_eq!(parked.state, PlaybackState::Paused);
        assert_eq!(parked.position, Duration::from_secs(30));
        assert_eq!(parked.scrub_travel, Duration::from_secs(10));
        assert_eq!(parked.track_token, loaded.track_token);
        assert_eq!(parked.playback_marker, Some(parked.position));
        assert_eq!(parked.marker_play_serial, 0);
        engine.command(PlaybackCommand::TogglePlayPause);
        let resumed = recv_snapshot(&rx).unwrap();
        assert_eq!(resumed.state, PlaybackState::Playing);
        assert_ne!(resumed.marker_play_serial, 0);
        clock.advance(Duration::from_secs(3));
        engine.command(PlaybackCommand::TogglePlayPause);
        let paused = recv_snapshot(&rx).unwrap();
        assert_eq!(paused.position, parked.position + Duration::from_secs(3));
        engine.command(PlaybackCommand::Play);
        let replay = recv_snapshot(&rx).unwrap();
        assert_eq!(replay.position, parked.position);
        assert_ne!(replay.marker_play_serial, resumed.marker_play_serial);
    }

    #[test]
    fn playback_marker_belongs_to_one_play_and_yields_to_manual_positioning() {
        let (engine, rx, _) = make_clocked_engine();
        engine.command(PlaybackCommand::LoadQueue(vec![PathBuf::from(
            "/fixture/a.wav",
        )]));
        let loaded = recv_snapshot(&rx).unwrap();
        let marker = Some(Duration::from_secs(12));
        let set = PlaybackCommand::SetPlaybackMarker {
            track_token: loaded.track_token,
            position: marker,
        };
        engine.command(set.clone());
        let stopped = recv_snapshot(&rx).unwrap();
        assert_eq!(stopped.playback_marker, marker);
        assert_eq!(stopped.position, Duration::ZERO);
        engine.command(PlaybackCommand::TogglePlayPause);
        assert_eq!(Some(recv_snapshot(&rx).unwrap().position), marker);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(5)));
        assert_eq!(recv_snapshot(&rx).unwrap().playback_marker, None);
        engine.command(set.clone());
        assert_eq!(recv_snapshot(&rx).unwrap().position, Duration::from_secs(5));
        engine.command(PlaybackCommand::Stop);
        assert_eq!(recv_snapshot(&rx).unwrap().playback_marker, None);
        engine.command(PlaybackCommand::PlayAt(0));
        assert_ne!(recv_snapshot(&rx).unwrap().track_token, loaded.track_token);
        engine.command(set);
        assert_eq!(recv_snapshot(&rx).unwrap().playback_marker, None);
    }

    #[test]
    fn a_cue_pauses_the_stopped_track_at_its_position_unless_its_file_changed() {
        let dir = std::env::temp_dir().join(format!("ferrous-mock-cue-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let track = dir.join("a.flac");
        std::fs::write(&track, b"audio").unwrap();
        let stamp = super::FileStamp::of(&track).expect("stamp");

        let (engine, rx) = make_test_engine();
        engine.command(PlaybackCommand::LoadQueue(vec![track.clone()]));
        engine.command(PlaybackCommand::Cue {
            position: Duration::from_secs(42),
            expected: super::FileStamp {
                modified_ns: stamp.modified_ns + 1,
                ..stamp
            },
        });
        let snapshot = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snapshot.current_file, Some(stamp));
        assert_eq!(snapshot.state, PlaybackState::Stopped);
        assert_eq!(snapshot.position, Duration::ZERO);

        engine.command(PlaybackCommand::Cue {
            position: Duration::from_secs(42),
            expected: stamp,
        });
        assert_eq!(
            recv_seeked_event(&rx, Duration::from_millis(100)),
            Some(Duration::from_secs(42))
        );
        let snapshot = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snapshot.state, PlaybackState::Paused);
        assert_eq!(snapshot.position, Duration::from_secs(42));
        assert_eq!(snapshot.current_queue_index, Some(0));

        // A file that is gone is reported, and its track stays stopped.
        let (engine, rx) = make_test_engine();
        let gone = dir.join("gone.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![gone.clone()]));
        engine.command(PlaybackCommand::Cue {
            position: Duration::from_secs(42),
            expected: stamp,
        });
        let deadline = Instant::now() + Duration::from_secs(1);
        let mut error = None;
        while error.is_none() && Instant::now() < deadline {
            if let Ok(PlaybackEvent::Error(reported)) = rx.recv_timeout(Duration::from_millis(10)) {
                error = Some(reported);
            }
        }
        let error = error.expect("the missing file is reported");
        assert_eq!(error.path.as_deref(), Some(gone.as_path()));
        assert_eq!(error.outcome, super::PlaybackErrorOutcome::NotResumed);
        let snapshot = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snapshot.state, PlaybackState::Stopped);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn batched_removal_preserves_surviving_current_position() {
        let (engine, rx) = make_test_engine();
        let paths: Vec<_> = (0..5)
            .map(|index| PathBuf::from(format!("/fixture/{index}.flac")))
            .collect();
        engine.command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.command(PlaybackCommand::PlayAt(3));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(42)));
        engine.command(PlaybackCommand::RemoveMany(vec![0, 2, 4]));
        let snapshot = recv_snapshot(&rx).expect("surviving track");
        assert_eq!(snapshot.current, Some(paths[3].clone()));
        assert_eq!(snapshot.current_queue_index, Some(1));
        assert_eq!(snapshot.position, Duration::from_secs(42));
        assert_eq!(snapshot.state, PlaybackState::Paused);
        engine.command(PlaybackCommand::RemoveMany(vec![1]));
        let snapshot = recv_snapshot(&rx).expect("replacement track");
        assert_eq!(snapshot.current, Some(paths[1].clone()));
        assert_eq!(snapshot.current_queue_index, Some(0));
        assert_eq!(snapshot.position, Duration::ZERO);
    }

    #[test]
    fn a_restored_queue_keeps_the_open_track_or_stops_at_its_current_row() {
        let (engine, rx) = make_test_engine();
        let paths: Vec<_> = (0..4)
            .map(|index| PathBuf::from(format!("/fixture/{index}.flac")))
            .collect();
        engine.command(PlaybackCommand::LoadQueue(paths[1..3].to_vec()));
        engine.command(PlaybackCommand::PlayAt(1));
        engine.command(PlaybackCommand::Play);
        // Paused, so the simulated position stays where the seek put it.
        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(42)));
        engine.command(PlaybackCommand::RestoreQueue {
            paths: paths.clone(),
            current: 2,
            play_next: super::PlayNextRestore::None,
        });
        let snapshot = recv_snapshot(&rx).expect("kept track");
        assert_eq!(snapshot.current, Some(paths[2].clone()));
        assert_eq!(snapshot.current_queue_index, Some(2));
        assert_eq!(snapshot.position, Duration::from_secs(42));
        assert_eq!(snapshot.state, PlaybackState::Paused);

        // The playing track is not in this queue: playback stops at row 1.
        let other = vec![
            PathBuf::from("/fixture/x.flac"),
            PathBuf::from("/fixture/y.flac"),
        ];
        engine.command(PlaybackCommand::RestoreQueue {
            paths: other.clone(),
            current: 1,
            play_next: super::PlayNextRestore::None,
        });
        let snapshot = recv_snapshot(&rx).expect("stopped");
        assert_eq!(snapshot.current, Some(other[1].clone()));
        assert_eq!(snapshot.state, PlaybackState::Stopped);
        assert_eq!(snapshot.position, Duration::ZERO);
    }

    /// An undo that puts rows back keeps the engine's own copy of a file
    /// queued twice, though the bridge's row, sent before it heard where the
    /// engine went, names the other copy: paused, and stopped, when Play
    /// starts that copy again.
    #[test]
    fn rows_put_back_keep_the_open_copy_of_a_repeated_track() {
        let a = PathBuf::from("/fixture/a.flac");
        let b = PathBuf::from("/fixture/b.flac");
        let c = PathBuf::from("/fixture/c.flac");
        for stop in [false, true] {
            let (engine, rx) = make_test_engine();
            engine.command(PlaybackCommand::LoadQueue(vec![
                a.clone(),
                a.clone(),
                c.clone(),
            ]));
            // The second A.
            engine.command(PlaybackCommand::PlayAt(1));
            engine.command(PlaybackCommand::Play);
            engine.command(PlaybackCommand::Pause);
            if stop {
                engine.command(PlaybackCommand::Stop);
            }
            // B goes back before the first A; the bridge names row 1, the
            // first A, as the current row.
            engine.command(PlaybackCommand::RestoreQueue {
                paths: vec![b.clone(), a.clone(), a.clone(), c.clone()],
                current: 1,
                play_next: super::PlayNextRestore::Reinserted {
                    rows: vec![0],
                    before: Vec::new(),
                },
            });
            if stop {
                engine.command(PlaybackCommand::Play);
            }
            let snapshot = recv_snapshot(&rx).expect("kept track");
            assert_eq!(snapshot.current.as_ref(), Some(&a), "stopped: {stop}");
            assert_eq!(snapshot.current_queue_index, Some(2), "stopped: {stop}");
        }
    }

    #[test]
    fn remapped_paths_keep_playback_and_are_used_for_later_tracks() {
        let (engine, rx) = make_test_engine();
        let paths: Vec<_> = ["a", "b", "c"]
            .iter()
            .map(|name| PathBuf::from(format!("/fixture/{name}.flac")))
            .collect();
        let renamed_b = PathBuf::from("/fixture/renamed-b.flac");
        let renamed_c = PathBuf::from("/fixture/renamed-c.flac");
        engine.command(PlaybackCommand::LoadQueue(paths.clone()));
        engine.command(PlaybackCommand::PlayAt(1));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(42)));
        let _ = recv_snapshot(&rx).expect("playing b");

        engine.command(PlaybackCommand::RemapPaths(std::sync::Arc::new(
            super::PathRenames::from([
                (paths[1].clone(), renamed_b.clone()),
                (paths[2].clone(), renamed_c.clone()),
            ]),
        )));
        let mut acknowledged = false;
        let mut remapped = None;
        let deadline = Instant::now() + Duration::from_millis(300);
        while remapped.is_none() && Instant::now() < deadline {
            match rx.recv_timeout(Duration::from_millis(10)) {
                Ok(PlaybackEvent::PathsRemapped) => acknowledged = true,
                Ok(PlaybackEvent::Snapshot(snapshot)) if acknowledged => remapped = Some(snapshot),
                Ok(PlaybackEvent::TrackChanged { .. }) => panic!("a rename is not a track change"),
                _ => {}
            }
        }
        let snapshot = remapped.expect("snapshot after the acknowledgement");
        assert_eq!(snapshot.current.as_ref(), Some(&renamed_b));
        assert_eq!(snapshot.current_queue_index, Some(1));
        assert_eq!(snapshot.state, PlaybackState::Playing);
        assert!(snapshot.position >= Duration::from_secs(42));

        engine.command(PlaybackCommand::Next);
        let snapshot = recv_snapshot(&rx).expect("next track");
        assert_eq!(snapshot.current.as_ref(), Some(&renamed_c));
        engine.command(PlaybackCommand::Stop);
        engine.command(PlaybackCommand::Play);
        let snapshot = recv_snapshot(&rx).expect("replayed");
        assert_eq!(snapshot.current.as_ref(), Some(&renamed_c));
        assert_eq!(snapshot.state, PlaybackState::Playing);
    }

    #[test]
    fn rapid_track_switch_keeps_current_consistent() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let c = PathBuf::from("/tmp/c.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.command(PlaybackCommand::PlayAt(2));
        engine.command(PlaybackCommand::Previous);
        engine.command(PlaybackCommand::Next);
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&c));
    }

    #[test]
    fn clear_queue_stops_and_resets_snapshot() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.mp3");
        engine.command(PlaybackCommand::LoadQueue(vec![a]));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::ClearQueue);
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current, None);
        assert_eq!(snap.state, PlaybackState::Stopped);
        assert_eq!(snap.position, Duration::ZERO);
    }

    #[test]
    fn a_started_queue_or_row_changes_track_once_and_its_snapshot_plays() {
        let old = PathBuf::from("/tmp/old.flac");
        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let cases = [
            (
                vec![old],
                PlaybackCommand::PlayQueue(vec![a.clone(), b.clone()]),
                &a,
                0,
            ),
            (
                vec![a.clone(), b.clone()],
                PlaybackCommand::StartAt(1),
                &b,
                1,
            ),
        ];
        for (queue, start, target, row) in cases {
            let case = format!("{start:?}");
            let (engine, rx) = make_test_engine();
            engine.command(PlaybackCommand::LoadQueue(queue));
            let loaded = recv_snapshot(&rx).expect("snapshot");
            assert_eq!(loaded.state, PlaybackState::Stopped, "{case}");

            engine.command(start);
            let mut changes = Vec::new();
            let deadline = Instant::now() + Duration::from_millis(300);
            let snapshot = loop {
                assert!(Instant::now() < deadline, "{case}: no snapshot of the row");
                match rx.recv_timeout(Duration::from_millis(10)) {
                    Ok(PlaybackEvent::TrackChanged {
                        path,
                        queue_index,
                        kind,
                        track_token,
                        snapshot,
                    }) => {
                        changes.push((path, queue_index, kind, track_token));
                        if snapshot.current.as_ref() == Some(target) {
                            break snapshot;
                        }
                    }
                    Ok(PlaybackEvent::Snapshot(snapshot))
                        if snapshot.current.as_ref() == Some(target) =>
                    {
                        break snapshot;
                    }
                    _ => {}
                }
            };
            assert!(
                matches!(
                    changes.as_slice(),
                    [(path, index, TrackChangeKind::Manual, token)]
                        if path == target && *index == row && *token == snapshot.track_token
                ),
                "{case}: {changes:?}"
            );
            assert_eq!(snapshot.state, PlaybackState::Playing, "{case}");
            assert_eq!(snapshot.current_queue_index, Some(row), "{case}");
        }
    }

    #[test]
    fn seek_only_advances_to_next_track_at_duration_boundary() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a.clone(), b.clone()]));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(120)));
        engine.command(PlaybackCommand::Poll);

        let pre_end = recv_snapshot(&rx).expect("snapshot pre-end");
        assert_eq!(pre_end.current.as_ref(), Some(&a));

        engine.command(PlaybackCommand::Seek(Duration::from_secs(180)));
        engine.command(PlaybackCommand::Poll);

        // The handoff at the boundary is a natural, gapless track change.
        let events = rx.until_answered();
        assert!(
            events.iter().any(|event| matches!(
                event,
                PlaybackEvent::TrackChanged { path, kind: TrackChangeKind::Gapless, .. }
                    if path == &b
            )),
            "gapless handoff track change in {events:?}"
        );
        let post_end = events
            .into_iter()
            .rev()
            .find_map(|event| match event {
                PlaybackEvent::Snapshot(snapshot)
                | PlaybackEvent::TrackChanged { snapshot, .. } => Some(snapshot),
                _ => None,
            })
            .expect("snapshot post-end");
        assert_eq!(post_end.current.as_ref(), Some(&b));
    }

    #[test]
    fn set_volume_clamps_to_unit_interval() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        engine.command(PlaybackCommand::SetVolume(1.7));
        engine.command(PlaybackCommand::Poll);
        let high = recv_snapshot(&rx).expect("snapshot high");
        assert!((high.volume - 1.0).abs() < f32::EPSILON);

        engine.command(PlaybackCommand::SetVolume(-0.4));
        engine.command(PlaybackCommand::Poll);
        let low = recv_snapshot(&rx).expect("snapshot low");
        assert!((low.volume - 0.0).abs() < f32::EPSILON);
    }

    #[test]
    fn seek_clamps_and_emits_seeked_event() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        engine.command(PlaybackCommand::LoadQueue(vec![PathBuf::from(
            "/tmp/a.flac",
        )]));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Seek(Duration::from_secs(999)));

        assert_eq!(
            recv_seeked_event(&rx, Duration::from_millis(300)),
            Some(Duration::from_secs(180))
        );
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.duration, Duration::from_secs(180));
        assert_eq!(snap.position, Duration::from_secs(180));
    }

    #[test]
    fn stopped_seek_is_refused_but_acknowledged() {
        let (engine, rx) = make_test_engine();
        let events = handle(
            &engine,
            &rx,
            [
                PlaybackCommand::LoadQueue(vec![PathBuf::from("/tmp/a.flac")]),
                PlaybackCommand::Seek(Duration::from_secs(42)),
            ],
        );
        assert!(!events
            .iter()
            .any(|event| matches!(event, PlaybackEvent::Seeked { .. })));
        let snap = last_snapshot(&events);
        assert_eq!(snap.position, Duration::ZERO);
        assert_eq!((snap.seek_serial, snap.seek_landed_serial), (1, 0));

        let events = handle(
            &engine,
            &rx,
            [
                PlaybackCommand::Play,
                PlaybackCommand::Seek(Duration::from_secs(42)),
            ],
        );
        assert!(events.iter().any(|event| matches!(
            event,
            PlaybackEvent::Seeked { position } if *position == Duration::from_secs(42)
        )));
        let snap = last_snapshot(&events);
        assert_eq!((snap.seek_serial, snap.seek_landed_serial), (2, 2));
    }

    #[test]
    fn add_to_queue_allows_navigation_into_appended_track() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a]));
        engine.command(PlaybackCommand::AddToQueue(vec![b.clone()]));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Next);
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&b));
    }

    #[test]
    fn remove_at_preserves_current_track_when_other_row_removed() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let c = PathBuf::from("/tmp/c.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.command(PlaybackCommand::PlayAt(2));
        engine.command(PlaybackCommand::RemoveAt(0));
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&c));
        assert_eq!(snap.current_queue_index, Some(1));
    }

    #[test]
    fn move_queue_keeps_current_track_identity() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let c = PathBuf::from("/tmp/c.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.command(PlaybackCommand::PlayAt(2));
        engine.command(PlaybackCommand::MoveQueue { from: 2, to: 0 });
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&c));
        assert_eq!(snap.current_queue_index, Some(0));
    }

    #[test]
    fn play_at_out_of_bounds_keeps_current_track() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.command(PlaybackCommand::PlayAt(1));
        engine.command(PlaybackCommand::PlayAt(99));
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&b));
    }

    #[test]
    fn play_at_without_play_stays_stopped() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a, b.clone()]));
        engine.command(PlaybackCommand::PlayAt(1));
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&b));
        assert_eq!(
            snap.state,
            PlaybackState::Stopped,
            "PlayAt alone must not start playback"
        );
    }

    /// A queue loaded at a later row, as a restored session loads it,
    /// changes track once, to that row, and starts no playback (#760).
    #[test]
    fn a_queue_loaded_at_a_row_changes_track_once_and_stays_stopped() {
        let paths: Vec<_> = (0..3)
            .map(|index| PathBuf::from(format!("/fixture/{index}.flac")))
            .collect();
        for (current, row) in [(1, 1), (2, 2), (9, 0)] {
            let (engine, rx) = make_test_engine();
            engine.command(PlaybackCommand::LoadQueueAt {
                paths: paths.clone(),
                current,
            });
            engine.command(PlaybackCommand::Poll);
            let mut changes = Vec::new();
            let deadline = Instant::now() + Duration::from_millis(300);
            let snapshot = loop {
                assert!(Instant::now() < deadline, "row {current}: no snapshot");
                match rx.recv_timeout(Duration::from_millis(10)) {
                    Ok(PlaybackEvent::TrackChanged {
                        path, queue_index, ..
                    }) => changes.push((path, queue_index)),
                    Ok(PlaybackEvent::Snapshot(snapshot)) => break snapshot,
                    _ => {}
                }
            };
            assert_eq!(changes, [(paths[row].clone(), row)], "row {current}");
            assert_eq!(snapshot.current.as_ref(), Some(&paths[row]));
            assert_eq!(snapshot.current_queue_index, Some(row));
            assert_eq!(snapshot.state, PlaybackState::Stopped, "row {current}");
            assert_eq!(snapshot.queue_commands, 1);
        }
    }

    #[test]
    fn previous_at_start_keeps_first_track() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a.clone(), b]));
        engine.command(PlaybackCommand::Previous);
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&a));
    }

    #[test]
    fn paused_navigation_resumes_playback() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        let c = PathBuf::from("/tmp/c.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![
            a.clone(),
            b.clone(),
            c.clone(),
        ]));
        engine.command(PlaybackCommand::PlayAt(1));
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Next);
        engine.command(PlaybackCommand::Poll);

        let next_snap = recv_snapshot(&rx).expect("snapshot next");
        assert_eq!(next_snap.current.as_ref(), Some(&c));
        assert_eq!(next_snap.state, PlaybackState::Playing);

        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Previous);
        engine.command(PlaybackCommand::Poll);

        let prev_snap = recv_snapshot(&rx).expect("snapshot previous");
        assert_eq!(prev_snap.current.as_ref(), Some(&b));
        assert_eq!(prev_snap.state, PlaybackState::Playing);
    }

    #[test]
    fn pause_from_stopped_keeps_stopped_state() {
        let (analysis_tx, _analysis_rx) = unbounded();

        let (engine, rx) = test_engine(PlaybackEngine::new(analysis_tx));

        let a = PathBuf::from("/tmp/a.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a.clone()]));
        engine.command(PlaybackCommand::Stop);
        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Poll);

        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.current.as_ref(), Some(&a));
        assert_eq!(snap.state, PlaybackState::Stopped);
        assert_eq!(snap.position, Duration::ZERO);
    }

    /// Send `commands` and collect the events up to the answer to the last.
    fn handle(
        engine: &TestEngine,
        rx: &TestEvents,
        commands: impl IntoIterator<Item = PlaybackCommand>,
    ) -> Vec<PlaybackEvent> {
        for command in commands {
            engine.command(command);
        }
        rx.until_answered()
    }

    fn track_changes(events: &[PlaybackEvent]) -> Vec<(PathBuf, usize, &'static str, u64)> {
        events
            .iter()
            .filter_map(|event| match event {
                PlaybackEvent::TrackChanged {
                    path,
                    queue_index,
                    kind,
                    track_token,
                    ..
                } => Some((
                    path.clone(),
                    *queue_index,
                    match kind {
                        TrackChangeKind::Manual => "manual",
                        TrackChangeKind::AudioTrack => "audio track",
                        TrackChangeKind::Gapless => "gapless",
                        TrackChangeKind::Natural => "natural",
                    },
                    *track_token,
                )),
                _ => None,
            })
            .collect()
    }

    fn last_snapshot(events: &[PlaybackEvent]) -> super::PlaybackSnapshot {
        events
            .iter()
            .rev()
            .find_map(|event| match event {
                PlaybackEvent::Snapshot(snapshot)
                | PlaybackEvent::TrackChanged { snapshot, .. } => Some(snapshot.clone()),
                _ => None,
            })
            .expect("snapshot")
    }

    /// Start playing `paths` and enter the about-to-finish window of the
    /// first track: the successor is staged but not audible yet. The first
    /// track ends once the returned clock advances by 100 ms.
    fn play_into_window(paths: &[PathBuf]) -> (TestEngine, TestEvents, ManualClock) {
        let (engine, rx, clock) = make_clocked_engine();
        let events = handle(
            &engine,
            &rx,
            [
                PlaybackCommand::LoadQueue(paths.to_vec()),
                PlaybackCommand::Play,
                PlaybackCommand::Seek(Duration::from_millis(179_900)),
                PlaybackCommand::Poll,
            ],
        );
        let snapshot = last_snapshot(&events);
        assert_eq!(snapshot.current.as_ref(), Some(&paths[0]));
        assert_eq!(snapshot.current_queue_index, Some(0));
        (engine, rx, clock)
    }

    #[test]
    fn navigation_inside_the_window_starts_from_the_audible_track() {
        let paths: Vec<_> = ["a", "b", "c"]
            .iter()
            .map(|name| PathBuf::from(format!("/fixture/{name}.flac")))
            .collect();
        let (engine, rx, _clock) = play_into_window(&paths);
        let events = handle(&engine, &rx, [PlaybackCommand::Next]);
        assert_eq!(
            track_changes(&events),
            vec![(paths[1].clone(), 1, "manual", 2)]
        );

        let (engine, rx, _clock) = play_into_window(&paths);
        let events = handle(
            &engine,
            &rx,
            [
                PlaybackCommand::Stop,
                PlaybackCommand::Play,
                PlaybackCommand::Poll,
            ],
        );
        assert!(track_changes(&events).is_empty());
        let snapshot = last_snapshot(&events);
        assert_eq!(snapshot.current.as_ref(), Some(&paths[0]));
        assert_eq!(snapshot.current_queue_index, Some(0));
        assert!(snapshot.position < Duration::from_secs(1));
    }

    #[test]
    fn stop_after_current_survives_a_seek_and_pause_but_not_a_track_change() {
        let paths = [
            PathBuf::from("/fixture/a.flac"),
            PathBuf::from("/fixture/b.mp3"),
        ];
        let (engine, rx, clock) = play_into_window(&paths);
        let arm = || PlaybackCommand::SetStopAfterCurrent {
            track_token: 1,
            enabled: true,
        };
        let events = handle(
            &engine,
            &rx,
            [
                arm(),
                PlaybackCommand::Pause,
                PlaybackCommand::Seek(Duration::from_secs(179)),
                PlaybackCommand::Play,
            ],
        );
        assert!(last_snapshot(&events).stop_after_current);
        clock.advance(Duration::from_secs(1));
        let events = handle(&engine, &rx, [PlaybackCommand::Poll, arm()]);
        assert!(track_changes(&events).is_empty());
        let stopped = last_snapshot(&events);
        assert_eq!(stopped.state, PlaybackState::Stopped);
        assert!(!stopped.stop_after_current);
        let events = handle(
            &engine,
            &rx,
            [PlaybackCommand::Play, arm(), PlaybackCommand::Next, arm()],
        );
        assert_eq!(last_snapshot(&events).current_queue_index, Some(1));
        assert!(!last_snapshot(&events).stop_after_current);
    }

    #[test]
    fn staged_successor_commits_at_the_boundary_after_queue_edits() {
        let paths: Vec<_> = ["a", "b", "c"]
            .iter()
            .map(|name| PathBuf::from(format!("/fixture/{name}.flac")))
            .collect();
        let (engine, rx, clock) = play_into_window(&paths);
        let events = handle(
            &engine,
            &rx,
            [PlaybackCommand::RemoveAt(2), PlaybackCommand::Poll],
        );
        assert!(track_changes(&events).is_empty(), "{events:?}");
        // Just before the boundary, the first track is still audible.
        clock.advance(Duration::from_millis(99));
        let events = handle(&engine, &rx, [PlaybackCommand::Poll]);
        assert!(track_changes(&events).is_empty(), "{events:?}");
        clock.advance(Duration::from_millis(1));
        let events = handle(&engine, &rx, [PlaybackCommand::Poll]);
        assert_eq!(
            track_changes(&events),
            vec![(paths[1].clone(), 1, "gapless", 2)]
        );
        let snapshot = last_snapshot(&events);
        assert_eq!(snapshot.current_queue_index, Some(1));
        assert_eq!(snapshot.track_token, 2);
    }

    #[test]
    fn repeat_one_and_duplicate_rows_report_every_play() {
        let a = PathBuf::from("/fixture/a.flac");
        let (engine, rx, _clock) = make_clocked_engine();
        let to_the_end = || {
            [
                PlaybackCommand::Seek(Duration::from_secs(180)),
                PlaybackCommand::Poll,
            ]
        };
        let mut commands = vec![
            PlaybackCommand::SetRepeatMode(super::RepeatMode::One),
            PlaybackCommand::LoadQueue(vec![a.clone(), a.clone()]),
            PlaybackCommand::Play,
        ];
        commands.extend(to_the_end());
        commands.extend(to_the_end());
        commands.push(PlaybackCommand::SetRepeatMode(super::RepeatMode::Off));
        commands.extend(to_the_end());
        let events = handle(&engine, &rx, commands);
        assert_eq!(
            track_changes(&events),
            vec![
                (a.clone(), 0, "manual", 1),
                (a.clone(), 0, "gapless", 2),
                (a.clone(), 0, "gapless", 3),
                (a.clone(), 1, "gapless", 4),
            ]
        );
        assert_eq!(last_snapshot(&events).track_token, 4);
    }

    #[test]
    fn end_of_stream_starts_cross_format_and_late_successors() {
        let a = PathBuf::from("/fixture/a.flac");
        let b = PathBuf::from("/fixture/b.mp3");
        let c = PathBuf::from("/fixture/c.flac");
        let (engine, rx, clock) = play_into_window(&[a, b.clone()]);
        let events = handle(&engine, &rx, [PlaybackCommand::AddToQueue(vec![c.clone()])]);
        assert!(track_changes(&events).is_empty(), "{events:?}");
        clock.advance(Duration::from_millis(100));
        let events = handle(&engine, &rx, [PlaybackCommand::Poll]);
        assert_eq!(track_changes(&events), vec![(b, 1, "natural", 2)]);

        let events = handle(
            &engine,
            &rx,
            [
                PlaybackCommand::Seek(Duration::from_millis(179_900)),
                PlaybackCommand::Poll,
                PlaybackCommand::RemoveAt(2),
                PlaybackCommand::AddToQueue(vec![c.clone()]),
            ],
        );
        assert!(track_changes(&events).is_empty(), "{events:?}");
        clock.advance(Duration::from_millis(100));
        let events = handle(&engine, &rx, [PlaybackCommand::Poll]);
        assert_eq!(track_changes(&events), vec![(c, 2, "natural", 3)]);
    }

    #[test]
    fn channel_levels_belong_to_the_play_that_was_adjusted() {
        let (engine, rx) = make_test_engine();
        engine.command(PlaybackCommand::LoadQueue(vec![
            "a.wav".into(),
            "b.wav".into(),
        ]));
        let first = recv_snapshot(&rx).unwrap();
        let edit = PlaybackCommand::ChannelLevels(super::ChannelLevelChange {
            track_token: first.track_token,
            adjustment: Some((63, 121)),
        });
        engine.command(edit.clone());
        assert_eq!(recv_snapshot(&rx).unwrap().channel_levels[63], 121);
        engine.command(PlaybackCommand::Next);
        engine.command(edit);
        assert!(recv_snapshot(&rx).unwrap().channel_levels.is_empty());
    }

    #[test]
    fn solos_add_up_and_leave_the_mutes_as_they_are() {
        let (engine, rx) = make_test_engine();
        // Mute channel 3.
        engine.command(PlaybackCommand::ToggleChannelMute(3));
        engine.command(PlaybackCommand::Poll);
        let _ = recv_snapshot(&rx).expect("snapshot");
        // Solo channel 0, then also channel 1 and channel 3, which was muted.
        engine.command(PlaybackCommand::SoloChannel(0));
        engine.command(PlaybackCommand::SoloChannel(1));
        engine.command(PlaybackCommand::SoloChannel(3));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, 0b1011);
        assert_eq!(snap.muted_channels_mask, 1 << 3);
        // Un-soloing one leaves the others.
        engine.command(PlaybackCommand::SoloChannel(0));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, 0b1010);
        assert_eq!(snap.muted_channels_mask, 1 << 3);
        // The last one leaves them too.
        engine.command(PlaybackCommand::SoloChannel(1));
        engine.command(PlaybackCommand::SoloChannel(3));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, 0);
        assert_eq!(snap.muted_channels_mask, 1 << 3);
    }

    #[test]
    fn solos_reach_the_last_channel_of_the_mask() {
        let (engine, rx) = make_test_engine();
        engine.command(PlaybackCommand::SoloChannel(9));
        engine.command(PlaybackCommand::SoloChannel(63));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, (1 << 63) | (1 << 9));
    }

    #[test]
    fn a_mute_during_solos_keeps_them() {
        let (engine, rx) = make_test_engine();
        engine.command(PlaybackCommand::SoloChannel(1));
        engine.command(PlaybackCommand::SoloChannel(2));
        // A soloed channel, and one the solos leave out.
        for channel in [1, 3] {
            engine.command(PlaybackCommand::ToggleChannelMute(channel));
            engine.command(PlaybackCommand::Poll);
            let snap = recv_snapshot(&rx).expect("snapshot");
            assert_eq!(snap.soloed_channels_mask, 0b0110);
            assert_eq!(snap.muted_channels_mask, 1 << channel);
            engine.command(PlaybackCommand::ToggleChannelMute(channel));
            engine.command(PlaybackCommand::Poll);
            let snap = recv_snapshot(&rx).expect("snapshot");
            assert_eq!(snap.soloed_channels_mask, 0b0110);
            assert_eq!(snap.muted_channels_mask, 0);
        }
    }

    #[test]
    fn manual_track_switch_resets_mute_and_solo() {
        let (engine, rx) = make_test_engine();
        let a = PathBuf::from("/tmp/a.flac");
        let b = PathBuf::from("/tmp/b.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a, b]));
        engine.command(PlaybackCommand::Poll);
        let _ = recv_snapshot(&rx).expect("snapshot");
        // Mute channel 0 and solo channel 1.
        engine.command(PlaybackCommand::ToggleChannelMute(0));
        engine.command(PlaybackCommand::SoloChannel(1));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.muted_channels_mask, 1 << 0);
        assert_eq!(snap.soloed_channels_mask, 1 << 1);
        // Switch to track B via Next.
        engine.command(PlaybackCommand::Next);
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.muted_channels_mask, 0);
        assert_eq!(snap.soloed_channels_mask, 0);
    }

    #[test]
    fn stop_resets_mute_and_solo() {
        let (engine, rx) = make_test_engine();
        engine.command(PlaybackCommand::ToggleChannelMute(0));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_ne!(snap.muted_channels_mask, 0);
        engine.command(PlaybackCommand::Stop);
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.muted_channels_mask, 0);
        assert_eq!(snap.soloed_channels_mask, 0);
    }

    #[test]
    fn play_pause_preserves_mute_and_solo() {
        let (engine, rx) = make_test_engine();
        let a = PathBuf::from("/tmp/a.flac");
        engine.command(PlaybackCommand::LoadQueue(vec![a]));
        engine.command(PlaybackCommand::Poll);
        let _ = recv_snapshot(&rx).expect("snapshot");
        // Mute channel 0 and solo channels 2 and 4.
        engine.command(PlaybackCommand::ToggleChannelMute(0));
        engine.command(PlaybackCommand::SoloChannel(2));
        engine.command(PlaybackCommand::SoloChannel(4));
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, 0b1_0100);
        assert_eq!(snap.muted_channels_mask, 1 << 0);
        // Pause and resume — mute/solo must survive.
        engine.command(PlaybackCommand::Pause);
        engine.command(PlaybackCommand::Play);
        engine.command(PlaybackCommand::Poll);
        let snap = recv_snapshot(&rx).expect("snapshot");
        assert_eq!(snap.soloed_channels_mask, 0b1_0100);
        assert_eq!(snap.muted_channels_mask, 1 << 0);
    }
}

mod channel_mix;
#[cfg(feature = "gst")]
mod channel_pan;
#[cfg(feature = "gst")]
mod collection_order;
#[cfg(feature = "gst")]
mod file_gain_tags;
#[cfg(feature = "gst")]
pub(crate) mod file_source;
#[cfg(all(test, feature = "gst"))]
mod gain_fixtures;
#[cfg(feature = "gst")]
mod gain_stage;
#[cfg(feature = "gst")]
pub(crate) mod parsebin_stall;
#[cfg(all(test, feature = "gst"))]
pub(crate) mod pipeline_trace;
mod queue;
#[cfg(feature = "gst")]
mod scrub;
#[cfg(feature = "gst")]
mod seek_locate;
#[cfg(feature = "gst")]
pub(crate) mod source_activation;
#[cfg(feature = "gst")]
mod source_gain_tags;
#[cfg(feature = "gst")]
mod stream_volume;
#[cfg(feature = "gst")]
mod video_source;

#[cfg(not(feature = "gst"))]
#[path = "backend_mock.rs"]
mod backend;

#[cfg(feature = "gst")]
#[path = "backend_gst.rs"]
mod backend;
/// For tests of other `playbin3` pipelines that hand over successors.
#[cfg(all(test, feature = "gst"))]
pub(crate) use backend::InputSwitches;
