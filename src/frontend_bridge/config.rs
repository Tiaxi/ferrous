// SPDX-License-Identifier: GPL-3.0-or-later

use std::fmt::Write as _;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

use serde_json::json;

use crate::analysis::{SpectrogramDisplayMode, SpectrogramViewMode};
use crate::playback::{
    volume_gain_to_level, volume_level_to_gain, FileStamp, PlaybackCommand, PlaybackEngine,
    PlaybackState, RepeatMode, ReplayGainMode,
};
use crate::save_cause::SaveProblem;

use super::{
    BridgeError, BridgeSettings, BridgeState, ErrorCategory, KeyboardShortcuts, LibrarySortMode,
    PlaybackPreferences, ViewerFullscreenMode,
};

#[derive(Debug, Clone, PartialEq, Default)]
pub(super) struct SessionSnapshot {
    pub(super) queue: Arc<[PathBuf]>,
    pub(super) selected_queue_index: Option<usize>,
    pub(super) current_queue_index: Option<usize>,
    pub(super) current_path: Option<PathBuf>,
    pub(super) library_expanded_keys: Vec<String>,
    pub(super) library_view_selection_key: String,
    pub(super) library_view_anchor_key: String,
    pub(super) library_view_anchor_offset: f32,
    pub(super) repeat_mode: RepeatMode,
    pub(super) shuffle_enabled: bool,
    /// The rows of `queue` marked to play next, in the order they play.
    /// They name rows, not paths, since the queue can hold a file twice.
    pub(super) play_next: Arc<[usize]>,
    /// Where the current track was paused or playing.
    pub(super) position: Option<SavedPosition>,
    /// Keys this build does not know, saved as they were.
    pub(super) unknown_keys: serde_json::Map<String, serde_json::Value>,
}

/// A position in the current track, with the stamp its file had then.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) struct SavedPosition {
    pub(super) position: Duration,
    /// The track's duration, if playback knew it then.
    pub(super) duration: Option<Duration>,
    pub(super) file: FileStamp,
}

/// The largest position in milliseconds that playback can seek to: a
/// `GStreamer` seek takes a signed 64-bit count of nanoseconds.
const MAX_POSITION_MS: u64 = i64::MAX.unsigned_abs() / 1_000_000;

/// The keys of the session file that this build reads and writes. Others
/// are kept as they were.
const SESSION_KEYS: &[&str] = &[
    "queue",
    "queue_path_bytes",
    "selected_queue_index",
    "current_queue_index",
    "current_path",
    "current_path_bytes",
    "library_expanded_keys",
    "library_view_selection_key",
    "library_view_anchor_key",
    "library_view_anchor_offset",
    "repeat_mode",
    "shuffle",
    "play_next",
    "playback_position",
];

pub(super) fn config_base_path() -> Option<PathBuf> {
    crate::paths::config_dir()
}

pub(super) fn settings_path() -> Option<PathBuf> {
    config_base_path().map(|base| base.join("settings.txt"))
}

pub(super) fn session_path() -> Option<PathBuf> {
    config_base_path().map(|base| base.join("session.json"))
}

pub(super) fn session_snapshot_for_state(state: &BridgeState) -> SessionSnapshot {
    let current_queue_index = super::queue::current_row(state);
    let current_path = current_queue_index.and(state.playback.current.clone());
    let mut library_expanded_keys = state.expanded_keys.iter().cloned().collect::<Vec<_>>();
    library_expanded_keys.sort_unstable();
    SessionSnapshot {
        queue: state.queue_sync.session_paths(&state.queue),
        selected_queue_index: state.selected_queue_index,
        current_queue_index,
        library_expanded_keys,
        library_view_selection_key: state.library_view_selection_key.clone(),
        library_view_anchor_key: state.library_view_anchor_key.clone(),
        library_view_anchor_offset: state.library_view_anchor_offset,
        repeat_mode: state.playback_preferences.repeat_mode,
        shuffle_enabled: state.playback_preferences.shuffle_enabled,
        play_next: state.queue_sync.play_next(),
        position: current_path.as_ref().and_then(|_| saved_position(state)),
        unknown_keys: state.session_unknown_keys.clone(),
        current_path,
    }
}

/// Where the current track is, while it plays or is paused away from its
/// start. A stopped track starts again from its beginning.
fn saved_position(state: &BridgeState) -> Option<SavedPosition> {
    let playback = &state.playback;
    if playback.state == PlaybackState::Stopped || playback.position.is_zero() {
        return None;
    }
    Some(SavedPosition {
        position: playback.position,
        duration: Some(playback.duration).filter(|duration| !duration.is_zero()),
        file: playback.recording_stamp()?,
    })
}

/// How often the position of a track that plays is saved. After a pause,
/// a stop, or a track change it is saved with the next periodic save, and
/// quitting saves it too.
pub(super) const PLAYING_POSITION_SAVE_INTERVAL: Duration = Duration::from_secs(30);

/// Comparing two Arcs of a slice can visit every row even when they share
/// storage. Only compare contents after an edit, which may have been undone.
fn rows_changed<T: PartialEq>(saved: &Arc<[T]>, next: &Arc<[T]>) -> bool {
    !Arc::ptr_eq(saved, next) && saved != next
}

/// Whether `next` has to be saved over `saved`, the session saved last.
/// While a track plays, its position changes all the time, so a change of
/// the position alone is saved only `since_position_save` after the last
/// save reached [`PLAYING_POSITION_SAVE_INTERVAL`].
pub(super) fn session_save_due(
    saved: Option<&SessionSnapshot>,
    next: &SessionSnapshot,
    playing: bool,
    since_position_save: Duration,
) -> bool {
    let Some(saved) = saved else {
        return true;
    };
    if saved.position != next.position
        && (!playing || since_position_save >= PLAYING_POSITION_SAVE_INTERVAL)
    {
        return true;
    }
    let SessionSnapshot {
        queue,
        selected_queue_index,
        current_queue_index,
        current_path,
        library_expanded_keys,
        library_view_selection_key,
        library_view_anchor_key,
        library_view_anchor_offset,
        repeat_mode,
        shuffle_enabled,
        play_next,
        position: _,
        unknown_keys,
    } = next;
    rows_changed(&saved.queue, queue)
        || saved.selected_queue_index != *selected_queue_index
        || saved.current_queue_index != *current_queue_index
        || saved.current_path != *current_path
        || saved.library_expanded_keys != *library_expanded_keys
        || saved.library_view_selection_key != *library_view_selection_key
        || saved.library_view_anchor_key != *library_view_anchor_key
        || saved.library_view_anchor_offset.to_bits() != library_view_anchor_offset.to_bits()
        || saved.repeat_mode != *repeat_mode
        || saved.shuffle_enabled != *shuffle_enabled
        || rows_changed(&saved.play_next, play_next)
        || saved.unknown_keys != *unknown_keys
}

pub(super) fn resolve_session_current_index(
    queue: &[PathBuf],
    current_queue_index: Option<usize>,
    current_path: Option<&PathBuf>,
) -> Option<usize> {
    if let Some(idx) = current_queue_index.filter(|idx| *idx < queue.len()) {
        return Some(idx);
    }
    current_path.and_then(|path| queue.iter().position(|queued| queued == path))
}

pub(super) fn apply_session_restore(
    state: &mut BridgeState,
    playback: &PlaybackEngine,
    session: Option<&SessionSnapshot>,
) {
    let Some(session) = session else {
        return;
    };
    state.queue = session.queue.to_vec();
    state.queue_sync.reset();
    state.queue_undo.forget();
    let restored_current_index = resolve_session_current_index(
        &state.queue,
        session.current_queue_index,
        session.current_path.as_ref(),
    );
    state.selected_queue_index = session
        .selected_queue_index
        .filter(|idx| *idx < state.queue.len())
        .or(restored_current_index);
    state.expanded_keys = session.library_expanded_keys.iter().cloned().collect();
    state
        .library_view_selection_key
        .clone_from(&session.library_view_selection_key);
    state
        .library_view_anchor_key
        .clone_from(&session.library_view_anchor_key);
    state.library_view_anchor_offset = session.library_view_anchor_offset;
    state.session_unknown_keys.clone_from(&session.unknown_keys);
    // Before the queue, which the engine orders for shuffle.
    state.playback_preferences = PlaybackPreferences {
        repeat_mode: session.repeat_mode,
        shuffle_enabled: session.shuffle_enabled,
    };
    state.playback.repeat_mode = session.repeat_mode;
    state.playback.shuffle_enabled = session.shuffle_enabled;
    playback.command(PlaybackCommand::SetRepeatMode(session.repeat_mode));
    playback.command(PlaybackCommand::SetShuffle(session.shuffle_enabled));
    if state.queue.is_empty() {
        return;
    }
    // The engine opens the restored row, stopped, in one track change.
    let load = PlaybackCommand::LoadQueueAt {
        paths: state.queue.clone(),
        current: restored_current_index.unwrap_or(0),
    };
    super::queue::send_queue_edit(state, playback, load);
    if let Some(idx) = restored_current_index {
        state.playback.current = state.queue.get(idx).cloned();
        state.playback.current_queue_index = Some(idx);
        state.restored_track_pending = true;
        // The position was saved for the track at `current_path`. The
        // engine opens it paused there, unless its file has changed since;
        // nothing starts playing.
        if let Some(saved) = session
            .position
            .filter(|_| state.playback.current.is_some())
            .filter(|_| state.playback.current == session.current_path)
        {
            playback.command(PlaybackCommand::Cue {
                position: saved.position,
                expected: saved.file,
            });
        }
    } else {
        state.playback.current_queue_index = None;
    }
    // After the current row, which the engine would unmark as it goes to
    // it: a marked current row plays again next.
    let play_next =
        crate::playback::play_next::sanitized(session.play_next.iter().copied(), state.queue.len());
    if !play_next.is_empty() {
        state.queue_sync.set_play_next(play_next.clone().into());
        super::queue::send_queue_edit(state, playback, PlaybackCommand::SetPlayNext(play_next));
    }
}

/// Only an absent file can safely start from defaults. A dangling
/// symlink still names a file the user may make available later.
fn read_config(path: &Path) -> io::Result<Option<String>> {
    match fs::read_to_string(path) {
        Ok(text) => Ok(Some(text)),
        Err(error)
            if error.kind() == io::ErrorKind::NotFound
                && fs::symlink_metadata(path)
                    .is_err_and(|e| e.kind() == io::ErrorKind::NotFound) =>
        {
            Ok(None)
        }
        Err(error) => Err(error),
    }
}

pub(super) fn load_session_snapshot() -> Result<Option<SessionSnapshot>, SaveFailure> {
    let Some(path) = session_path() else {
        return Ok(None);
    };
    let failed = |error| {
        SaveFailure::not_loaded(
            &path,
            "The saved queue couldn\u{2019}t be loaded. Ferrous will leave the original file unchanged.",
            &error,
        )
    };
    let Some(text) = read_config(&path).map_err(failed)? else {
        return Ok(None);
    };
    parse_session_text(&text).map(Some).ok_or_else(|| {
        failed(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid session or missing queue",
        ))
    })
}

pub(super) fn parse_session_text(text: &str) -> Option<SessionSnapshot> {
    let value = serde_json::from_str::<serde_json::Value>(text).ok()?;
    let queue_values = value.get("queue")?.as_array()?;
    // Dropping a row would shift every saved index and path override after it.
    let mut queue = queue_values
        .iter()
        .map(|v| v.as_str().map(PathBuf::from))
        .collect::<Option<Vec<_>>>()?;
    if let Some(raw_paths) = value
        .get("queue_path_bytes")
        .and_then(serde_json::Value::as_object)
    {
        for (index, raw) in raw_paths {
            let entry = index.parse::<usize>().ok().and_then(|i| queue.get_mut(i));
            if let (Some(entry), Some(path)) = (entry, raw.as_str().and_then(path_from_hex)) {
                *entry = path;
            }
        }
    }
    let selected_queue_index = value
        .get("selected_queue_index")
        .and_then(serde_json::Value::as_u64)
        .and_then(|value| usize::try_from(value).ok());
    let current_queue_index = value
        .get("current_queue_index")
        .and_then(serde_json::Value::as_u64)
        .and_then(|value| usize::try_from(value).ok());
    let current_path = value
        .get("current_path_bytes")
        .and_then(serde_json::Value::as_str)
        .and_then(path_from_hex)
        .or_else(|| {
            value
                .get("current_path")
                .and_then(serde_json::Value::as_str)
                .map(PathBuf::from)
        });
    let library_expanded_keys = value
        .get("library_expanded_keys")
        .and_then(serde_json::Value::as_array)
        .map(|values| {
            values
                .iter()
                .filter_map(serde_json::Value::as_str)
                .map(ToString::to_string)
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();
    let library_view_selection_key = value
        .get("library_view_selection_key")
        .and_then(serde_json::Value::as_str)
        .unwrap_or_default()
        .to_string();
    let library_view_anchor_key = value
        .get("library_view_anchor_key")
        .and_then(serde_json::Value::as_str)
        .unwrap_or_default()
        .to_string();
    let library_view_anchor_offset = value
        .get("library_view_anchor_offset")
        .and_then(|offset| offset.to_string().parse::<f32>().ok())
        .filter(|offset| offset.is_finite())
        .map_or(0.0, |offset| {
            offset.clamp(
                -super::MAX_LIBRARY_VIEW_ANCHOR_OFFSET,
                super::MAX_LIBRARY_VIEW_ANCHOR_OFFSET,
            )
        });
    Some(SessionSnapshot {
        queue: queue.into(),
        selected_queue_index,
        current_queue_index,
        current_path,
        library_expanded_keys,
        library_view_selection_key,
        library_view_anchor_key,
        library_view_anchor_offset,
        repeat_mode: value
            .get("repeat_mode")
            .and_then(serde_json::Value::as_str)
            .and_then(parse_repeat_mode)
            .unwrap_or_default(),
        shuffle_enabled: value
            .get("shuffle")
            .and_then(serde_json::Value::as_bool)
            .unwrap_or_default(),
        play_next: value
            .get("play_next")
            .and_then(serde_json::Value::as_array)
            .map(|rows| {
                rows.iter()
                    .filter_map(serde_json::Value::as_u64)
                    .filter_map(|row| usize::try_from(row).ok())
                    .collect()
            })
            .unwrap_or_default(),
        position: value
            .get("playback_position")
            .and_then(parse_saved_position),
        unknown_keys: unknown_session_keys(&value),
    })
}

/// The keys of a session file that this build does not know.
fn unknown_session_keys(value: &serde_json::Value) -> serde_json::Map<String, serde_json::Value> {
    value
        .as_object()
        .map(|object| {
            object
                .iter()
                .filter(|(key, _)| !SESSION_KEYS.contains(&key.as_str()))
                .map(|(key, value)| (key.clone(), value.clone()))
                .collect()
        })
        .unwrap_or_default()
}

fn repeat_mode_value(mode: RepeatMode) -> &'static str {
    match mode {
        RepeatMode::Off => "off",
        RepeatMode::One => "one",
        RepeatMode::All => "all",
    }
}

fn parse_repeat_mode(value: &str) -> Option<RepeatMode> {
    match value {
        "off" => Some(RepeatMode::Off),
        "one" => Some(RepeatMode::One),
        "all" => Some(RepeatMode::All),
        _ => None,
    }
}

/// A position saved by [`format_session_text`]; `None` unless every part is
/// there, and the position is past the start, before the track's end, and
/// one that playback can seek to.
fn parse_saved_position(value: &serde_json::Value) -> Option<SavedPosition> {
    let number = |key: &str| value.get(key).and_then(serde_json::Value::as_u64);
    let millis = number("ms").filter(|ms| (1..=MAX_POSITION_MS).contains(ms))?;
    let position = Duration::from_millis(millis);
    let duration = match value.get("duration_ms") {
        None => None,
        Some(duration) => Some(Duration::from_millis(duration.as_u64()?)),
    };
    if duration.is_some_and(|duration| position >= duration) {
        return None;
    }
    Some(SavedPosition {
        position,
        duration,
        file: FileStamp {
            size: number("file_size")?,
            modified_ns: number("file_modified_ns")?,
        },
    })
}

pub(super) fn format_session_text(session: &SessionSnapshot) -> String {
    let mut payload = json!({
        "queue": session
            .queue
            .iter()
            .map(|p| p.to_string_lossy().to_string())
            .collect::<Vec<_>>(),
        "selected_queue_index": session.selected_queue_index,
        "current_queue_index": session.current_queue_index,
        "current_path": session
            .current_path
            .as_ref()
            .map(|p| p.to_string_lossy().to_string()),
        "library_expanded_keys": &session.library_expanded_keys,
        "library_view_selection_key": &session.library_view_selection_key,
        "library_view_anchor_key": &session.library_view_anchor_key,
        "library_view_anchor_offset": session.library_view_anchor_offset,
        "repeat_mode": repeat_mode_value(session.repeat_mode),
        "shuffle": session.shuffle_enabled,
    });
    if !session.play_next.is_empty() {
        payload["play_next"] = json!(session.play_next.as_ref());
    }
    if let Some(saved) = session.position {
        payload["playback_position"] = json!({
            "ms": u64::try_from(saved.position.as_millis()).unwrap_or(u64::MAX),
            "file_size": saved.file.size,
            "file_modified_ns": saved.file.modified_ns,
        });
        if let Some(duration) = saved.duration {
            payload["playback_position"]["duration_ms"] = u64::try_from(duration.as_millis())
                .unwrap_or(u64::MAX)
                .into();
        }
    }
    // JSON strings hold only Unicode, so a path that is not UTF-8 is also
    // saved as its bytes. Builds that don't read them still find each entry
    // at its index.
    let raw_queue_paths: serde_json::Map<String, serde_json::Value> = session
        .queue
        .iter()
        .enumerate()
        .filter_map(|(index, path)| Some((index.to_string(), path_to_hex(path)?.into())))
        .collect();
    if !raw_queue_paths.is_empty() {
        payload["queue_path_bytes"] = raw_queue_paths.into();
    }
    if let Some(raw) = session.current_path.as_deref().and_then(path_to_hex) {
        payload["current_path_bytes"] = raw.into();
    }
    if let Some(object) = payload.as_object_mut() {
        for (key, value) in &session.unknown_keys {
            object.entry(key.clone()).or_insert_with(|| value.clone());
        }
    }
    serde_json::to_string_pretty(&payload).unwrap_or_else(|_| "{}".to_string())
}

/// The bytes of `path` in hex, if it is not UTF-8 and so cannot be saved as
/// a JSON string.
#[cfg(unix)]
fn path_to_hex(path: &Path) -> Option<String> {
    use std::os::unix::ffi::OsStrExt;
    path.to_str()
        .is_none()
        .then(|| data_encoding::HEXLOWER.encode(path.as_os_str().as_bytes()))
}

#[cfg(not(unix))]
fn path_to_hex(_path: &Path) -> Option<String> {
    None
}

/// The path saved by [`path_to_hex`].
#[cfg(unix)]
fn path_from_hex(hex: &str) -> Option<PathBuf> {
    use std::os::unix::ffi::OsStringExt;
    let bytes = data_encoding::HEXLOWER_PERMISSIVE
        .decode(hex.as_bytes())
        .ok()?;
    Some(PathBuf::from(std::ffi::OsString::from_vec(bytes)))
}

#[cfg(not(unix))]
fn path_from_hex(_hex: &str) -> Option<PathBuf> {
    None
}

/// Save the queue and library view for the next start.
///
/// # Errors
///
/// Returns why the session cannot be saved.
pub(super) fn save_session_snapshot(session: &SessionSnapshot) -> Result<(), SaveFailure> {
    let Some(path) = session_path() else {
        return Err(SaveFailure::no_config_dir());
    };
    write_config_file(&path, format_session_text(session).as_bytes())
        .map_err(|failure| failure.explained(QUEUE_SAVE_FAILED))
}

pub(super) fn load_settings_into(settings: &mut BridgeSettings) -> Result<(), SaveFailure> {
    let Some(path) = settings_path() else {
        return Ok(());
    };
    if let Some(text) = read_config(&path).map_err(|error| {
        SaveFailure::not_loaded(
            &path,
            "Settings couldn\u{2019}t be loaded. Ferrous will leave the original file unchanged.",
            &error,
        )
    })? {
        parse_settings_text(settings, &text);
    }
    Ok(())
}

/// Parse a flag saved as `0` or `1` into `flag`, leaving it as it is if the
/// value is not a number.
fn parse_flag(value: &str, flag: &mut bool) {
    if let Ok(x) = value.parse::<i32>() {
        *flag = x != 0;
    }
}

/// Parse a settings value in the unit interval, rejecting NaN and infinities.
fn parse_unit_f32(value: &str) -> Option<f32> {
    value
        .parse::<f32>()
        .ok()
        .filter(|x| x.is_finite())
        .map(|x| x.clamp(0.0, 1.0))
}

/// Apply the settings line `key=value` to the `ReplayGain` settings, if it
/// is one of theirs. Returns whether it is.
fn parse_replay_gain_setting(settings: &mut BridgeSettings, key: &str, value: &str) -> bool {
    match key {
        "replaygain_mode" => {
            if let Some(mode) = ReplayGainMode::parse_settings_value(value) {
                settings.replay_gain.mode = mode;
            }
        }
        "replaygain_preamp_db" => {
            if let Some(db) = parse_replay_gain_db(value) {
                settings.replay_gain.preamp_db = db;
            }
        }
        "replaygain_untagged_db" => {
            if let Some(db) = parse_replay_gain_db(value) {
                settings.replay_gain.untagged_db = db;
            }
        }
        "replaygain_show_in_status_bar" => {
            parse_flag(value, &mut settings.show_replay_gain_in_status_bar);
        }
        _ => return false,
    }
    true
}

/// Reads a Last.fm setting into `integrations` if `key` is one of its
/// keys. Returns whether it is.
fn parse_lastfm_setting(
    integrations: &mut super::BridgeIntegrationSettings,
    key: &str,
    value: &str,
) -> bool {
    match key {
        "lastfm_scrobbling_enabled" => {
            parse_flag(value, &mut integrations.lastfm_scrobbling_enabled);
        }
        "lastfm_show_scrobble_progress" => {
            parse_flag(value, &mut integrations.lastfm_show_scrobble_progress);
        }
        "lastfm_now_playing_short_tracks" => {
            parse_flag(value, &mut integrations.lastfm_now_playing_short_tracks);
        }
        "lastfm_send_scrobbles_at_play_end" => {
            parse_flag(value, &mut integrations.lastfm_send_scrobbles_at_play_end);
        }
        "lastfm_username" => integrations.lastfm_username = value.to_string(),
        _ => return false,
    }
    true
}

/// A `ReplayGain` gain in dB, clamped to the range the settings offer.
fn parse_replay_gain_db(value: &str) -> Option<f32> {
    let db = value.parse::<f32>().ok().filter(|db| db.is_finite())?;
    Some(
        crate::playback::ReplayGainSettings {
            preamp_db: db,
            ..Default::default()
        }
        .clamped()
        .preamp_db,
    )
}

/// Apply the settings line `key=value` to the settings only the UI uses, if
/// it is one of theirs. Returns whether it is.
fn parse_ui_setting(settings: &mut BridgeSettings, key: &str, value: &str) -> bool {
    super::window_layout::parse_setting(&mut settings.window, key, value)
        || super::queue_columns::parse_setting(&mut settings.queue_columns, key, value)
        || super::keyboard_shortcuts::parse_setting(&mut settings.keyboard_shortcuts, key, value)
}

pub(super) fn parse_settings_text(settings: &mut BridgeSettings, text: &str) {
    // Builds before the cubic volume scale saved only `volume`, the linear
    // gain.  Convert it to the level with the same loudness, unless the file
    // also has `volume_cubic`, the level itself.
    let mut legacy_volume_gain = None;
    let mut volume_level = None;
    // The level meter was on by default until it moved into the pane, so a
    // settings file without its key is from a build that showed it.
    if text.lines().any(|line| line.contains('=')) {
        settings.display.show_level_meter = true;
    }
    settings.unknown_lines.clear();
    settings.audio_output = crate::playback::AudioOutput::default();
    // The file has every changed shortcut; one it no longer has is the
    // default again.
    settings.keyboard_shortcuts = KeyboardShortcuts::default();
    for line in text.lines() {
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        let key = k.trim();
        let value = v.trim();
        let display = &mut settings.display;
        match key {
            "audio_output" => {
                settings.audio_output.device = serde_json::from_str::<(String, String)>(value)
                    .ok()
                    .and_then(|(id, name)| crate::playback::AudioDevice::new(id, name));
            }
            "pause_on_output_disconnect" => {
                parse_flag(value, &mut settings.audio_output.pause_on_disconnect);
            }
            "volume" => legacy_volume_gain = parse_unit_f32(value).or(legacy_volume_gain),
            "volume_cubic" => volume_level = parse_unit_f32(value).or(volume_level),
            "fft_size" => {
                if let Ok(x) = value.parse::<usize>() {
                    settings.fft_size = x.clamp(512, 8192).next_power_of_two();
                }
            }
            "spectrogram_view_mode" => {
                if let Some(mode) = SpectrogramViewMode::parse_settings_value(value) {
                    settings.spectrogram_view_mode = mode;
                }
            }
            "spectrogram_display_mode" => {
                if let Some(mode) = SpectrogramDisplayMode::parse_settings_value(value) {
                    settings.spectrogram_display_mode = mode;
                }
            }
            "viewer_fullscreen_mode" => {
                if let Some(mode) = ViewerFullscreenMode::parse_settings_value(value) {
                    settings.viewer_fullscreen_mode = mode;
                }
            }
            "db_range" => {
                if let Some(x) = value.parse::<f32>().ok().filter(|x| x.is_finite()) {
                    settings.db_range = x.clamp(50.0, 150.0);
                }
            }
            "log_scale" => parse_flag(value, &mut display.log_scale),
            "show_level_meter" => parse_flag(value, &mut display.show_level_meter),
            "show_fps" => parse_flag(value, &mut display.show_fps),
            "prevent_display_sleep_in_fullscreen" => {
                parse_flag(value, &mut display.prevent_display_sleep_in_fullscreen);
            }
            "show_fullscreen_title_strip" => {
                parse_flag(value, &mut display.show_fullscreen_title_strip);
            }
            "show_spectrogram_crosshair" => {
                parse_flag(value, &mut display.show_spectrogram_crosshair);
            }
            "show_frequency_legend" => parse_flag(value, &mut display.show_frequency_legend),
            "show_spectrogram_scale" => parse_flag(value, &mut display.show_spectrogram_scale),
            "channel_buttons_visibility" => {
                if let Ok(x) = value.parse::<u8>() {
                    display.channel_buttons_visibility = x.min(2);
                }
            }
            "spectrogram_zoom_enabled" => parse_flag(value, &mut display.spectrogram_zoom_enabled),
            "spectrogram_frequency_cap" => {
                parse_flag(value, &mut display.spectrogram_frequency_cap);
            }
            "stretch_short_tracks" => parse_flag(value, &mut display.stretch_short_tracks),
            "system_media_controls_enabled" => parse_flag(
                value,
                &mut settings.integrations.system_media_controls_enabled,
            ),
            "library_sort_mode" => {
                if let Ok(x) = value.parse::<i32>() {
                    settings.library_sort_mode = LibrarySortMode::from_i32(x);
                }
            }
            "include_videos" => parse_flag(value, &mut settings.include_videos),
            "library_watch_enabled" => parse_flag(value, &mut settings.library_watch_enabled),
            _ if parse_lastfm_setting(&mut settings.integrations, key, value) => {}
            _ if parse_replay_gain_setting(settings, key, value) => {}
            _ if parse_ui_setting(settings, key, value) => {}
            // Kept for the build that wrote it.
            _ => settings.unknown_lines.push(line.to_string()),
        }
    }
    if let Some(level) = volume_level.or_else(|| legacy_volume_gain.map(volume_gain_to_level)) {
        settings.volume = level;
    }
}

/// Save the settings.
///
/// # Errors
///
/// Returns why the settings cannot be saved.
pub(super) fn save_settings(settings: &BridgeSettings) -> Result<(), SaveFailure> {
    let Some(path) = settings_path() else {
        return Err(SaveFailure::no_config_dir());
    };
    write_config_file(&path, format_settings_text(settings).as_bytes())
        .map_err(|failure| failure.explained(SETTINGS_SAVE_FAILED))
}

pub(super) const QUEUE_SAVE_FAILED: &str = "The queue couldn\u{2019}t be saved for the next start";
pub(super) const SETTINGS_SAVE_FAILED: &str = "Settings couldn\u{2019}t be saved";

/// Why a file in the config directory could not be saved.
#[derive(Debug, Clone)]
pub(super) struct SaveFailure {
    /// What could not be saved, such as "Settings couldn't be saved", with
    /// no system's text in it.
    what: &'static str,
    /// Why, in plain words for the UI, and the system's text.
    pub(super) problem: SaveProblem,
    /// The file and the kind of error, which stay the same while a save
    /// keeps failing the same way.
    pub(super) identity: (PathBuf, io::ErrorKind),
}

impl SaveFailure {
    fn not_loaded(path: &Path, what: &'static str, error: &io::Error) -> Self {
        Self {
            what,
            problem: SaveProblem {
                cause: crate::save_cause::SaveCause::NotLoaded,
                folder: path.parent().map(Path::to_path_buf),
                detail: format!("failed to load {}: {error}", path.display()),
            },
            identity: (path.to_path_buf(), error.kind()),
        }
    }

    /// The original was never loaded. Even if it is readable now, only
    /// create a new file once the user has moved the original aside.
    pub(super) fn save_after_load_failure(
        &self,
        what: &'static str,
        format: impl FnOnce() -> String,
    ) -> Result<(), Self> {
        let path = &self.identity.0;
        if !fs::symlink_metadata(path).is_err_and(|err| err.kind() == io::ErrorKind::NotFound) {
            return Err(self.clone());
        }
        ensure_config_folder(path).map_err(|failure| failure.explained(what))?;
        crate::safe_save::create_file(path, format().as_bytes()).map_err(|error| Self {
            what,
            problem: SaveProblem::other(error).saving(path),
            identity: (path.clone(), io::ErrorKind::Other),
        })
    }

    fn no_config_dir() -> Self {
        Self {
            what: "Settings and the queue can\u{2019}t be saved",
            problem: SaveProblem::other("neither XDG_CONFIG_HOME nor HOME is set"),
            identity: (PathBuf::new(), io::ErrorKind::NotFound),
        }
    }

    fn explained(self, what: &'static str) -> Self {
        Self { what, ..self }
    }

    /// What Recent Issues shows: what couldn't be saved as the title, the
    /// system's text apart, about the file.
    pub(super) fn bridge_error(&self) -> BridgeError {
        BridgeError::error(ErrorCategory::Settings, self.what)
            .about(self.identity.0.to_string_lossy())
            .with_detail(self.problem.detail.clone())
    }
}

fn ensure_config_folder(path: &Path) -> Result<(), SaveFailure> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|error| SaveFailure {
            what: "",
            // The folder it could not be created in: the nearest that is
            // there.
            problem: SaveProblem::io(
                error.kind(),
                format!("failed to create {}: {error}", parent.display()),
            )
            .saving_in_nearest(path),
            identity: (parent.to_path_buf(), error.kind()),
        })?;
    }
    Ok(())
}

/// Write a file in the config directory without a crash or a concurrent
/// save leaving it truncated; see [`crate::safe_save::write_file`].
fn write_config_file(path: &Path, bytes: &[u8]) -> Result<(), SaveFailure> {
    ensure_config_folder(path)?;
    crate::safe_save::write_file(path, bytes).map_err(|failure| SaveFailure {
        what: "",
        // In the folder of the file it saves, past a link to it.
        problem: SaveProblem::io(failure.error.kind(), failure.to_string()).saving(&failure.path),
        identity: (failure.path, failure.error.kind()),
    })
}

pub(super) fn format_settings_text(settings: &BridgeSettings) -> String {
    // `volume` keeps the linear gain so older builds play at the same loudness.
    let mut text = format!(
        "volume_cubic={:.4}\nvolume={:.6}\nfft_size={}\nspectrogram_view_mode={}\nspectrogram_display_mode={}\nviewer_fullscreen_mode={}\ndb_range={:.2}\nlog_scale={}\nshow_fps={}\nshow_level_meter={}\nprevent_display_sleep_in_fullscreen={}\nshow_fullscreen_title_strip={}\nshow_spectrogram_crosshair={}\nshow_spectrogram_scale={}\nshow_frequency_legend={}\nchannel_buttons_visibility={}\nspectrogram_zoom_enabled={}\nspectrogram_frequency_cap={}\nstretch_short_tracks={}\nsystem_media_controls_enabled={}\nlibrary_sort_mode={}\nlastfm_scrobbling_enabled={}\nlastfm_username={}\nlastfm_show_scrobble_progress={}\nlastfm_now_playing_short_tracks={}\nlastfm_send_scrobbles_at_play_end={}\nlibrary_watch_enabled={}\ninclude_videos={}\nreplaygain_mode={}\nreplaygain_preamp_db={:.1}\nreplaygain_untagged_db={:.1}\nreplaygain_show_in_status_bar={}\n",
        settings.volume,
        volume_level_to_gain(settings.volume),
        settings.fft_size,
        settings.spectrogram_view_mode.settings_value(),
        settings.spectrogram_display_mode.settings_value(),
        settings.viewer_fullscreen_mode.settings_value(),
        settings.db_range,
        i32::from(settings.display.log_scale),
        i32::from(settings.display.show_fps),
        i32::from(settings.display.show_level_meter),
        i32::from(settings.display.prevent_display_sleep_in_fullscreen),
        i32::from(settings.display.show_fullscreen_title_strip),
        i32::from(settings.display.show_spectrogram_crosshair),
        i32::from(settings.display.show_spectrogram_scale),
        i32::from(settings.display.show_frequency_legend),
        settings.display.channel_buttons_visibility,
        i32::from(settings.display.spectrogram_zoom_enabled),
        i32::from(settings.display.spectrogram_frequency_cap),
        i32::from(settings.display.stretch_short_tracks),
        i32::from(settings.integrations.system_media_controls_enabled),
        settings.library_sort_mode.to_i32(),
        i32::from(settings.integrations.lastfm_scrobbling_enabled),
        settings.integrations.lastfm_username,
        i32::from(settings.integrations.lastfm_show_scrobble_progress),
        i32::from(settings.integrations.lastfm_now_playing_short_tracks),
        i32::from(settings.integrations.lastfm_send_scrobbles_at_play_end),
        i32::from(settings.library_watch_enabled),i32::from(settings.include_videos),
        settings.replay_gain.mode.settings_value(),
        settings.replay_gain.preamp_db,
        settings.replay_gain.untagged_db,
        i32::from(settings.show_replay_gain_in_status_bar),
    );
    if let Some(device) = &settings.audio_output.device {
        let _ = writeln!(text, "audio_output={}", json!([device.id, device.name]));
    }
    text.push_str(if settings.audio_output.pause_on_disconnect {
        "pause_on_output_disconnect=1\n"
    } else {
        "pause_on_output_disconnect=0\n"
    });
    super::window_layout::format_settings(&settings.window, &mut text);
    super::queue_columns::format_settings(&settings.queue_columns, &mut text);
    super::keyboard_shortcuts::format_settings(&settings.keyboard_shortcuts, &mut text);
    for line in &settings.unknown_lines {
        text.push_str(line);
        text.push('\n');
    }
    text
}

#[cfg(test)]
mod tests {
    use super::super::{
        BridgeDisplaySettings, BridgeIntegrationSettings, QueueColumnSettings, QueueColumnWidths,
        WindowLayout,
    };
    use super::*;
    use std::path::PathBuf;

    fn p(path: &str) -> PathBuf {
        PathBuf::from(path)
    }

    #[test]
    fn level_meter_is_off_for_a_new_install() {
        let mut settings = BridgeSettings::default();
        assert!(!settings.display.show_level_meter);
        // No settings file, or an empty one, is a new install.
        parse_settings_text(&mut settings, "");
        assert!(!settings.display.show_level_meter);
    }

    #[test]
    fn level_meter_keeps_an_existing_users_value() {
        // A file from before the default changed, without the key, kept the
        // meter on by default.
        let mut settings = BridgeSettings::default();
        parse_settings_text(&mut settings, "volume=0.5\nfft_size=4096\n");
        assert!(settings.display.show_level_meter);
        // A saved value stays what it was.
        for (text, enabled) in [
            ("show_level_meter=0\n", false),
            ("show_level_meter=1\n", true),
        ] {
            let mut settings = BridgeSettings::default();
            parse_settings_text(&mut settings, &format!("volume=0.5\n{text}"));
            assert_eq!(settings.display.show_level_meter, enabled, "{text}");
        }
    }

    #[test]
    fn invalid_or_missing_audio_output_uses_system_default() {
        let mut settings = BridgeSettings::default();
        for line in ["", "not-json", r#"["","DAC"]"#, r#"["a\nb","DAC"]"#] {
            parse_settings_text(&mut settings, &format!("audio_output={line}\n"));
            assert_eq!(
                settings.audio_output,
                crate::playback::AudioOutput::default()
            );
        }
    }

    #[test]
    fn level_meter_setting_roundtrips_both_values() {
        let mut settings = BridgeSettings::default();
        for enabled in [false, true] {
            settings.display.show_level_meter = enabled;
            let mut parsed = BridgeSettings::default();
            parse_settings_text(&mut parsed, &format_settings_text(&settings));
            assert_eq!(parsed.display.show_level_meter, enabled);
        }
    }

    #[test]
    fn settings_roundtrip_text_format() {
        let settings = BridgeSettings {
            volume: 0.42,
            audio_output: crate::playback::AudioOutput {
                device: crate::playback::AudioDevice::new("sink.1".into(), "Ääni = USB".into()),
                pause_on_disconnect: false,
            },
            replay_gain: crate::playback::ReplayGainSettings {
                mode: ReplayGainMode::Album,
                preamp_db: -2.5,
                untagged_db: 4.0,
            },
            show_replay_gain_in_status_bar: false,
            fft_size: 2048,
            spectrogram_view_mode: SpectrogramViewMode::PerChannel,
            spectrogram_display_mode: SpectrogramDisplayMode::Rolling,
            viewer_fullscreen_mode: ViewerFullscreenMode::WholeScreen,
            db_range: 77.5,
            display: BridgeDisplaySettings {
                log_scale: true,
                show_fps: true,
                show_level_meter: true,
                prevent_display_sleep_in_fullscreen: false,
                show_fullscreen_title_strip: false,
                show_spectrogram_crosshair: true,
                show_spectrogram_scale: true,
                show_frequency_legend: false,
                channel_buttons_visibility: 1,
                spectrogram_zoom_enabled: true,
                spectrogram_frequency_cap: true,
                stretch_short_tracks: false,
            },
            library_sort_mode: LibrarySortMode::Title,
            library_watch_enabled: false,
            include_videos: true,
            integrations: BridgeIntegrationSettings {
                system_media_controls_enabled: false,
                lastfm_scrobbling_enabled: true,
                lastfm_username: "tester".to_string(),
                lastfm_show_scrobble_progress: false,
                lastfm_now_playing_short_tracks: false,
                lastfm_send_scrobbles_at_play_end: true,
            },
            window: WindowLayout::default(),
            queue_columns: QueueColumnSettings::default(),
            keyboard_shortcuts: super::super::KeyboardShortcuts::default(),
            unknown_lines: Vec::new(),
        };
        let text = format_settings_text(&settings);
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert!((parsed.volume - 0.42).abs() < 0.0001);
        assert_eq!(parsed.fft_size, 2048);
        assert_eq!(
            parsed.spectrogram_view_mode,
            SpectrogramViewMode::PerChannel
        );
        assert_eq!(
            parsed.viewer_fullscreen_mode,
            ViewerFullscreenMode::WholeScreen
        );
        assert!((parsed.db_range - 77.5).abs() < 0.0001);
        assert!(parsed.display.log_scale);
        assert!(parsed.display.show_fps);
        assert!(!parsed.display.prevent_display_sleep_in_fullscreen);
        assert!(!parsed.display.show_fullscreen_title_strip);
        assert!(parsed.display.show_spectrogram_crosshair);
        assert!(parsed.display.show_spectrogram_scale);
        assert!(!parsed.display.show_frequency_legend);
        assert!(parsed.display.spectrogram_zoom_enabled);
        assert!(parsed.display.spectrogram_frequency_cap);
        assert!(!parsed.display.stretch_short_tracks);
        assert!(!parsed.integrations.system_media_controls_enabled);
        assert_eq!(parsed.library_sort_mode, LibrarySortMode::Title);
        assert!(parsed.integrations.lastfm_scrobbling_enabled);
        assert_eq!(parsed.integrations.lastfm_username, "tester");
        assert!(!parsed.integrations.lastfm_show_scrobble_progress);
        assert!(!parsed.integrations.lastfm_now_playing_short_tracks);
        assert!(parsed.integrations.lastfm_send_scrobbles_at_play_end);
        assert!(!parsed.library_watch_enabled);
        assert_eq!(parsed.audio_output, settings.audio_output);
        assert_eq!(parsed.replay_gain, settings.replay_gain);
        assert!(!parsed.show_replay_gain_in_status_bar);
    }

    #[test]
    fn replay_gain_is_off_by_default_and_shows_in_the_status_bar() {
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, "volume_cubic=0.5\n");
        assert_eq!(
            parsed.replay_gain,
            crate::playback::ReplayGainSettings {
                mode: ReplayGainMode::Off,
                preamp_db: 0.0,
                untagged_db: 0.0,
            }
        );
        assert!(parsed.show_replay_gain_in_status_bar);
        let text = format_settings_text(&BridgeSettings::default());
        for line in [
            "replaygain_mode=off",
            "replaygain_preamp_db=0.0",
            "replaygain_untagged_db=0.0",
            "replaygain_show_in_status_bar=1",
        ] {
            assert!(text.lines().any(|l| l == line), "{line} in {text}");
        }
    }

    #[test]
    fn replay_gain_auto_mode_is_saved_and_read_back() {
        let mut settings = BridgeSettings::default();
        settings.replay_gain.mode = ReplayGainMode::Auto;
        let text = format_settings_text(&settings);
        assert!(
            text.lines().any(|line| line == "replaygain_mode=auto"),
            "{text}"
        );
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert_eq!(parsed.replay_gain.mode, ReplayGainMode::Auto);
        // As the mode's code too.
        let mut parsed = BridgeSettings::default();
        parse_settings_text(
            &mut parsed,
            "replaygain_mode=3
",
        );
        assert_eq!(parsed.replay_gain.mode, ReplayGainMode::Auto);
    }

    #[test]
    fn replay_gain_settings_out_of_range_are_clamped_and_unknown_values_ignored() {
        let mut parsed = BridgeSettings::default();
        parse_settings_text(
            &mut parsed,
            "replaygain_mode=track\nreplaygain_preamp_db=40\nreplaygain_untagged_db=-99.5\n\
             replaygain_unknown=1\n",
        );
        assert_eq!(parsed.replay_gain.mode, ReplayGainMode::Track);
        assert!((parsed.replay_gain.preamp_db - 15.0).abs() < f32::EPSILON);
        assert!((parsed.replay_gain.untagged_db + 15.0).abs() < f32::EPSILON);
        assert_eq!(parsed.unknown_lines, ["replaygain_unknown=1"]);
        parse_settings_text(
            &mut parsed,
            "replaygain_mode=loud\nreplaygain_preamp_db=nan\nreplaygain_untagged_db=x\n",
        );
        assert_eq!(parsed.replay_gain.mode, ReplayGainMode::Track);
        assert!((parsed.replay_gain.preamp_db - 15.0).abs() < f32::EPSILON);
        assert!((parsed.replay_gain.untagged_db + 15.0).abs() < f32::EPSILON);
    }

    /// A switch of the settings: its key, a settings file from before it
    /// was added, and the value it has in such a file and in a new install.
    struct SwitchSetting {
        key: &'static str,
        older_file: &'static str,
        default: bool,
        get: fn(&BridgeSettings) -> bool,
        set: fn(&mut BridgeSettings, bool),
    }

    #[test]
    fn switches_default_in_older_settings_files_and_roundtrip_both_values() {
        let switches = [
            SwitchSetting {
                key: "lastfm_show_scrobble_progress",
                older_file: "volume=0.5\nlastfm_scrobbling_enabled=1\n",
                default: true,
                get: |settings| settings.integrations.lastfm_show_scrobble_progress,
                set: |settings, on| settings.integrations.lastfm_show_scrobble_progress = on,
            },
            // On: a track too short to scrobble shows as now playing, as
            // before the setting.
            SwitchSetting {
                key: "lastfm_now_playing_short_tracks",
                older_file:
                    "volume=0.5\nlastfm_scrobbling_enabled=1\nlastfm_show_scrobble_progress=0\n",
                default: true,
                get: |settings| settings.integrations.lastfm_now_playing_short_tracks,
                set: |settings, on| settings.integrations.lastfm_now_playing_short_tracks = on,
            },
            // Off: a scrobble is sent as soon as its play qualifies, as
            // before the setting.
            SwitchSetting {
                key: "lastfm_send_scrobbles_at_play_end",
                older_file:
                    "volume=0.5\nlastfm_scrobbling_enabled=1\nlastfm_now_playing_short_tracks=0\n",
                default: false,
                get: |settings| settings.integrations.lastfm_send_scrobbles_at_play_end,
                set: |settings, on| settings.integrations.lastfm_send_scrobbles_at_play_end = on,
            },
            SwitchSetting {
                key: "spectrogram_frequency_cap",
                older_file: "volume=0.5\nfft_size=2048\n",
                default: false,
                get: |settings| settings.display.spectrogram_frequency_cap,
                set: |settings, on| settings.display.spectrogram_frequency_cap = on,
            },
            SwitchSetting {
                key: "stretch_short_tracks",
                older_file: "volume=0.5\nspectrogram_zoom_enabled=1\n",
                default: true,
                get: |settings| settings.display.stretch_short_tracks,
                set: |settings, on| settings.display.stretch_short_tracks = on,
            },
            // Off: the fullscreen viewers show their corner plate.
            SwitchSetting {
                key: "show_fullscreen_title_strip",
                older_file: "volume=0.5\nviewer_fullscreen_mode=whole_screen\n",
                default: false,
                get: |settings| settings.display.show_fullscreen_title_strip,
                set: |settings, on| settings.display.show_fullscreen_title_strip = on,
            },
            SwitchSetting {
                key: "library_watch_enabled",
                older_file: "volume=0.5\nlibrary_sort_mode=1\n",
                default: true,
                get: |settings| settings.library_watch_enabled,
                set: |settings, on| settings.library_watch_enabled = on,
            },
        ];
        for switch in switches {
            let key = switch.key;
            assert_eq!(
                (switch.get)(&BridgeSettings::default()),
                switch.default,
                "{key} in a new install"
            );
            let mut settings = BridgeSettings::default();
            parse_settings_text(&mut settings, switch.older_file);
            assert_eq!(
                (switch.get)(&settings),
                switch.default,
                "{key} in an older settings file"
            );
            for on in [false, true] {
                (switch.set)(&mut settings, on);
                let text = format_settings_text(&settings);
                assert!(
                    text.contains(&format!("{key}={}\n", i32::from(on))),
                    "{text}"
                );
                let mut parsed = BridgeSettings::default();
                parse_settings_text(&mut parsed, &text);
                assert_eq!((switch.get)(&parsed), on, "{key}");
                assert!(
                    parsed.unknown_lines.is_empty(),
                    "{key}: {:?}",
                    parsed.unknown_lines
                );
            }
        }
    }

    #[test]
    fn settings_this_build_does_not_know_are_saved_as_they_were() {
        let mut settings = BridgeSettings::default();
        let text = "volume_cubic=0.5\nfuture_key=some value\nlibrary_watch_enabled=0\n\
                    another.future = 1 \n";
        parse_settings_text(&mut settings, text);
        settings.volume = 0.25;

        let saved = format_settings_text(&settings);
        assert!(saved.contains("\nfuture_key=some value\n"), "{saved}");
        assert!(saved.contains("\nanother.future = 1 \n"), "{saved}");
        assert!(saved.contains("volume_cubic=0.2500\n"), "{saved}");
        assert!(saved.contains("library_watch_enabled=0\n"), "{saved}");
        assert_eq!(saved.matches("volume_cubic=").count(), 1);
        // Loading again keeps them once.
        let mut reloaded = BridgeSettings::default();
        parse_settings_text(&mut reloaded, &saved);
        parse_settings_text(&mut reloaded, &saved);
        assert_eq!(format_settings_text(&reloaded), saved);
    }

    #[test]
    fn the_window_layout_is_saved_with_the_settings_and_keeps_unknown_lines() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(&mut settings, "volume_cubic=0.5\nfuture_key=1\n");
        assert_eq!(settings.window, WindowLayout::default(), "older files");
        settings.window = WindowLayout {
            geometry: Some(super::super::WindowGeometry {
                x: 10,
                y: 20,
                width: 1100,
                height: 700,
            }),
            maximized: true,
            sidebar_width_ratio: Some(0.2),
            queue_height_ratio: Some(0.7),
            visualization_mode: 1,
            follow_current_track: false,
            panes_locked: true,
        };
        let text = format_settings_text(&settings);
        assert!(text.contains("\npanes_locked=1\n"), "{text}");
        assert!(
            text.contains("\nwindow_geometry=10,20,1100,700\n"),
            "{text}"
        );
        assert!(text.contains("\nfuture_key=1\n"), "{text}");
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert_eq!(parsed.window, settings.window);
        assert_eq!(parsed.unknown_lines, vec!["future_key=1".to_string()]);
        assert_eq!(format_settings_text(&parsed), text);
    }

    #[test]
    fn changed_keyboard_shortcuts_are_saved_with_the_settings_and_keep_unknown_lines() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(&mut settings, "volume_cubic=0.5\nfuture_key=1\n");
        assert!(settings.keyboard_shortcuts.is_empty(), "older files");
        assert!(
            !format_settings_text(&settings).contains("shortcut."),
            "the defaults are never written"
        );

        // A newer build's action is kept as it is, a cleared one stays
        // cleared, and lines the settings could not keep are dropped.
        let mut settings = BridgeSettings::default();
        parse_settings_text(
            &mut settings,
            "volume_cubic=0.5\n\
             shortcut.play_pause=Media Play; Space\n\
             shortcut.future_action=Ctrl+Alt+J\n\
             shortcut.stop=\n\
             shortcut.Bad-Id=Ctrl+B\n\
             future_key=1\n",
        );
        assert_eq!(
            settings.keyboard_shortcuts.iter().collect::<Vec<_>>(),
            vec![
                ("future_action", "Ctrl+Alt+J"),
                ("play_pause", "Media Play; Space"),
                ("stop", ""),
            ]
        );
        let text = format_settings_text(&settings);
        assert!(
            text.contains(
                "\nshortcut.future_action=Ctrl+Alt+J\nshortcut.play_pause=Media Play; Space\n\
                 shortcut.stop=\n"
            ),
            "{text}"
        );
        assert!(!text.contains("Bad-Id"), "{text}");
        assert!(text.contains("\nfuture_key=1\n"), "{text}");
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert_eq!(parsed.keyboard_shortcuts, settings.keyboard_shortcuts);
        assert_eq!(parsed.unknown_lines, vec!["future_key=1".to_string()]);
        assert_eq!(format_settings_text(&parsed), text);

        // Read again from a file without them, as when the settings are
        // loaded again, every shortcut is the default again.
        parse_settings_text(&mut parsed, "volume_cubic=0.5\nshortcut.find=Ctrl+K\n");
        assert_eq!(
            parsed.keyboard_shortcuts.iter().collect::<Vec<_>>(),
            vec![("find", "Ctrl+K")]
        );
    }

    #[test]
    fn queue_column_widths_are_saved_with_the_settings_and_keep_unknown_lines() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(&mut settings, "volume_cubic=0.5\nfuture_key=1\n");
        assert_eq!(
            settings.queue_columns,
            QueueColumnSettings::default(),
            "older files"
        );
        assert!(
            !format_settings_text(&settings).contains("queue_column_widths"),
            "no line until a column is resized"
        );

        // Bad entries are dropped; a newer build's column is kept.
        let mut settings = BridgeSettings::default();
        parse_settings_text(
            &mut settings,
            "volume_cubic=0.5\n\
             queue_column_widths=artist:170,album:99999,length:76,title:abc,genre:120\n\
             future_key=1\n",
        );
        assert_eq!(
            settings.queue_columns.widths,
            QueueColumnWidths {
                artist: Some(170),
                album: None,
                length: Some(76),
            }
        );
        let text = format_settings_text(&settings);
        assert!(
            text.contains("\nqueue_column_widths=artist:170,length:76,genre:120\n"),
            "{text}"
        );
        assert!(text.contains("\nfuture_key=1\n"), "{text}");
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert_eq!(parsed.queue_columns, settings.queue_columns);
        assert_eq!(parsed.unknown_lines, vec!["future_key=1".to_string()]);
        assert_eq!(format_settings_text(&parsed), text);
    }

    #[test]
    fn legacy_linear_volume_keeps_its_loudness_on_the_cubic_scale() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(&mut settings, "volume=0.5\n");
        assert!(
            (settings.volume - 0.793_700_5).abs() < 1e-5,
            "{}",
            settings.volume
        );
        assert!((volume_level_to_gain(settings.volume) - 0.5).abs() < 1e-5);
    }

    #[test]
    fn cubic_volume_level_wins_over_legacy_gain_in_any_order() {
        for text in [
            "volume=0.125\nvolume_cubic=0.3\n",
            "volume_cubic=0.3\nvolume=0.125\n",
        ] {
            let mut settings = BridgeSettings::default();
            parse_settings_text(&mut settings, text);
            assert!((settings.volume - 0.3).abs() < 1e-6, "{text:?}");
        }
    }

    #[test]
    fn settings_save_volume_level_and_linear_gain_for_older_builds() {
        let settings = BridgeSettings {
            volume: 0.5,
            ..BridgeSettings::default()
        };
        let text = format_settings_text(&settings);
        assert!(text.contains("volume_cubic=0.5000\n"), "{text}");
        assert!(text.contains("\nvolume=0.125000\n"), "{text}");
    }

    #[test]
    fn non_finite_volume_values_are_ignored() {
        let mut settings = BridgeSettings {
            volume: 0.4,
            ..BridgeSettings::default()
        };
        parse_settings_text(&mut settings, "volume_cubic=NaN\nvolume=inf\n");
        assert!((settings.volume - 0.4).abs() < f32::EPSILON);
    }

    #[test]
    fn settings_parse_clamps_invalid_ranges() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(
            &mut settings,
            "volume=2.5\nfft_size=111\nspectrogram_view_mode=bad\nviewer_fullscreen_mode=bad\ndb_range=500\nlog_scale=0\nshow_fps=1\nsystem_media_controls_enabled=0\nlibrary_sort_mode=0\n",
        );
        assert_eq!(settings.volume, 1.0);
        assert_eq!(settings.fft_size, 512);
        assert_eq!(settings.spectrogram_view_mode, SpectrogramViewMode::Downmix);
        assert_eq!(
            settings.viewer_fullscreen_mode,
            ViewerFullscreenMode::WithinWindow
        );
        assert_eq!(settings.db_range, 150.0);
        assert!(!settings.display.log_scale);
        assert!(settings.display.show_fps);
        assert!(!settings.integrations.system_media_controls_enabled);
        assert_eq!(settings.library_sort_mode, LibrarySortMode::Year);
        assert!(!settings.integrations.lastfm_scrobbling_enabled);
        assert!(settings.integrations.lastfm_username.is_empty());

        parse_settings_text(&mut settings, "db_range=10\n");
        assert_eq!(settings.db_range, 50.0);
        for invalid in ["NaN", "inf", "-inf"] {
            let mut settings = BridgeSettings::default();
            let default_range = settings.db_range;
            parse_settings_text(&mut settings, &format!("db_range={invalid}\n"));
            assert_eq!(settings.db_range, default_range, "{invalid}");
            parse_settings_text(
                &mut settings,
                &format!("db_range=77.5\ndb_range={invalid}\n"),
            );
            assert_eq!(settings.db_range, 77.5, "{invalid}");
        }
    }

    #[test]
    fn settings_default_system_media_controls_enabled_when_omitted() {
        let mut settings = BridgeSettings::default();
        parse_settings_text(
            &mut settings,
            "volume=0.5\nfft_size=2048\nspectrogram_view_mode=per_channel\nviewer_fullscreen_mode=whole_screen\ndb_range=80\nlog_scale=1\nshow_fps=0\nlibrary_sort_mode=1\n",
        );
        assert!(settings.integrations.system_media_controls_enabled);
        assert!(settings.display.prevent_display_sleep_in_fullscreen);
        assert_eq!(
            settings.spectrogram_view_mode,
            SpectrogramViewMode::PerChannel
        );
        assert_eq!(
            settings.viewer_fullscreen_mode,
            ViewerFullscreenMode::WholeScreen
        );
    }

    #[test]
    fn settings_roundtrip_crosshair_and_scale() {
        let settings = BridgeSettings {
            display: BridgeDisplaySettings {
                log_scale: false,
                show_fps: false,
                show_level_meter: true,
                prevent_display_sleep_in_fullscreen: true,
                show_fullscreen_title_strip: true,
                show_spectrogram_crosshair: true,
                show_spectrogram_scale: true,
                show_frequency_legend: false,
                channel_buttons_visibility: 1,
                spectrogram_zoom_enabled: true,
                spectrogram_frequency_cap: false,
                stretch_short_tracks: true,
            },
            ..BridgeSettings::default()
        };
        let text = format_settings_text(&settings);
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert!(parsed.display.show_spectrogram_crosshair);
        assert!(parsed.display.show_spectrogram_scale);
        assert!(!parsed.display.show_frequency_legend);

        // Verify defaults when keys are absent.
        let mut empty_parsed = BridgeSettings::default();
        parse_settings_text(&mut empty_parsed, "volume=1.0\n");
        assert!(!empty_parsed.display.show_spectrogram_crosshair);
        assert!(!empty_parsed.display.show_spectrogram_scale);
        assert!(empty_parsed.display.show_frequency_legend);
    }

    #[test]
    fn channel_buttons_visibility_persists() {
        let mut settings = BridgeSettings::default();
        settings.display.channel_buttons_visibility = 2;
        let text = format_settings_text(&settings);
        let mut restored = BridgeSettings::default();
        parse_settings_text(&mut restored, &text);
        assert_eq!(restored.display.channel_buttons_visibility, 2);
    }

    #[test]
    fn channel_buttons_visibility_clamps_out_of_range() {
        let mut settings = BridgeSettings::default();
        // Parse an out-of-range value — should clamp to 2.
        parse_settings_text(&mut settings, "channel_buttons_visibility=99\n");
        assert_eq!(settings.display.channel_buttons_visibility, 2);
        // Parse a negative string — u8 parse fails, default stays.
        let mut settings2 = BridgeSettings::default();
        parse_settings_text(&mut settings2, "channel_buttons_visibility=-1\n");
        assert_eq!(settings2.display.channel_buttons_visibility, 1); // default
    }

    #[test]
    fn settings_roundtrip_zoom_enabled() {
        let mut settings = BridgeSettings::default();
        settings.display.spectrogram_zoom_enabled = false;
        let text = format_settings_text(&settings);
        let mut parsed = BridgeSettings::default();
        parse_settings_text(&mut parsed, &text);
        assert!(!parsed.display.spectrogram_zoom_enabled);

        // Default (key absent) should be true.
        let mut default_parsed = BridgeSettings::default();
        parse_settings_text(&mut default_parsed, "volume=1.0\n");
        assert!(default_parsed.display.spectrogram_zoom_enabled);
    }

    #[test]
    fn session_roundtrip_text_format() {
        let session = SessionSnapshot {
            queue: [p("/a.flac"), p("/b.flac")].into(),
            selected_queue_index: Some(1),
            current_queue_index: Some(0),
            current_path: Some(p("/a.flac")),
            library_expanded_keys: vec![
                "album|/music|Artist|Album".to_string(),
                "artist|/music|Artist".to_string(),
            ],
            library_view_selection_key: "track|/music/Artist/Album/a.flac".to_string(),
            library_view_anchor_key: "album|/music|Artist|Album".to_string(),
            library_view_anchor_offset: 7.5,
            repeat_mode: RepeatMode::One,
            shuffle_enabled: true,
            play_next: [1, 0].into(),
            position: Some(SavedPosition {
                position: Duration::from_millis(83_250),
                duration: Some(Duration::from_millis(241_000)),
                file: FileStamp {
                    size: 31_337_000,
                    modified_ns: 1_761_000_000_123_456_789,
                },
            }),
            unknown_keys: serde_json::Map::new(),
        };
        let text = format_session_text(&session);
        let parsed = parse_session_text(&text).expect("parse session text");
        assert_eq!(parsed, session);
    }

    #[test]
    fn library_view_anchor_offset_survives_rows_taller_than_the_default() {
        // Rows follow the font size, so the view's top can be well over
        // 24 pixels into the row at it.
        for offset in [40.0_f32, -40.0, 300.0] {
            let session = SessionSnapshot {
                library_view_anchor_key: "album|/music|Artist|Album".to_string(),
                library_view_anchor_offset: offset,
                ..SessionSnapshot::default()
            };
            let parsed =
                parse_session_text(&format_session_text(&session)).expect("parse session text");
            assert!(
                (parsed.library_view_anchor_offset - offset).abs() < f32::EPSILON,
                "{offset} came back as {}",
                parsed.library_view_anchor_offset
            );
        }
        let parsed = parse_session_text(r#"{"queue": [], "library_view_anchor_offset": 1e9}"#)
            .expect("parse session text");
        assert!(
            (parsed.library_view_anchor_offset - super::super::MAX_LIBRARY_VIEW_ANCHOR_OFFSET)
                .abs()
                < f32::EPSILON
        );
    }

    #[cfg(unix)]
    #[test]
    fn paths_that_are_not_utf8_survive_a_saved_session() {
        use std::os::unix::ffi::OsStringExt;
        let raw = PathBuf::from(std::ffi::OsString::from_vec(
            b"/music/Bj\xf6rk/01 \xe9t\xe9.flac".to_vec(),
        ));
        let session = SessionSnapshot {
            queue: [p("/a.flac"), raw.clone(), p("/b.flac")].into(),
            selected_queue_index: Some(1),
            current_queue_index: Some(1),
            current_path: Some(raw.clone()),
            ..SessionSnapshot::default()
        };
        let text = format_session_text(&session);
        assert_eq!(
            parse_session_text(&text).expect("parse session text"),
            session
        );

        // The format stays readable by builds that only know the strings:
        // every entry is at its index, and the others are as before.
        let value: serde_json::Value = serde_json::from_str(&text).expect("json");
        let queue = value["queue"].as_array().expect("queue");
        assert_eq!(queue.len(), 3);
        assert_eq!(queue[0], "/a.flac");
        assert_eq!(queue[2], "/b.flac");
        assert!(queue[1].as_str().is_some());
        assert!(value.get("queue_path_bytes").is_some());

        // A session without the bytes reads as before.
        let utf8 = SessionSnapshot {
            queue: [p("/a.flac")].into(),
            current_path: Some(p("/a.flac")),
            ..SessionSnapshot::default()
        };
        let text = format_session_text(&utf8);
        assert!(!text.contains("_bytes"), "{text}");
        assert_eq!(parse_session_text(&text).expect("parse session text"), utf8);
    }

    fn stamp() -> FileStamp {
        FileStamp {
            size: 4_096,
            modified_ns: 1_700_000_000_000_000_001,
        }
    }

    fn at(millis: u64) -> Option<SavedPosition> {
        Some(SavedPosition {
            position: Duration::from_millis(millis),
            duration: None,
            file: stamp(),
        })
    }

    #[test]
    fn a_session_from_an_older_build_restores_repeat_and_shuffle_off_and_no_position() {
        let text = r#"{"queue": ["/a.flac"], "current_queue_index": 0, "current_path": "/a.flac"}"#;
        let parsed = parse_session_text(text).expect("parse session text");
        assert_eq!(parsed.repeat_mode, RepeatMode::Off);
        assert!(!parsed.shuffle_enabled);
        assert_eq!(parsed.position, None);
        assert!(parsed.unknown_keys.is_empty());
    }

    #[test]
    fn corrupt_repeat_shuffle_and_position_values_are_ignored() {
        for (repeat, shuffle, position) in [
            (
                r#""sometimes""#,
                r#""yes""#,
                r#"{"ms": -5, "file_size": 1, "file_modified_ns": 2}"#,
            ),
            ("3", "1", r#"{"ms": 1000, "file_size": 1}"#),
            (
                "null",
                "null",
                r#"{"ms": "1000", "file_size": 1, "file_modified_ns": 2}"#,
            ),
            (r#""ONE""#, "[]", r#"[1000, 1, 2]"#),
            (
                r#""all ""#,
                "{}",
                r#"{"ms": 0, "file_size": 1, "file_modified_ns": 2}"#,
            ),
            (
                r#""one""#,
                "true",
                r#"{"ms": 1.5e3, "file_size": 1, "file_modified_ns": 2}"#,
            ),
        ] {
            let text = format!(
                r#"{{"queue": ["/a.flac"], "repeat_mode": {repeat}, "shuffle": {shuffle}, "playback_position": {position}}}"#
            );
            let parsed = parse_session_text(&text).expect("parse session text");
            let expected_repeat = if repeat == r#""one""# {
                RepeatMode::One
            } else {
                RepeatMode::Off
            };
            assert_eq!(parsed.repeat_mode, expected_repeat, "{text}");
            assert_eq!(parsed.shuffle_enabled, shuffle == "true", "{text}");
            assert_eq!(parsed.position, None, "{text}");
            // A key this build knows is not kept as an unknown one.
            assert!(parsed.unknown_keys.is_empty(), "{text}");
        }
    }

    #[test]
    fn positions_playback_cannot_seek_to_are_not_restored() {
        let parse = |position: &str| {
            let text = format!(
                r#"{{"queue": ["/a.flac"], "playback_position": {{{position}, "file_size": 1, "file_modified_ns": 2}}}}"#
            );
            parse_session_text(&text)
                .expect("parse session text")
                .position
                .map(|saved| saved.position)
        };
        // Saturated, as a corrupt or hand-edited file may have it.
        assert_eq!(parse(&format!(r#""ms": {}"#, u64::MAX)), None);
        assert_eq!(parse(&format!(r#""ms": {}"#, MAX_POSITION_MS + 1)), None);
        assert_eq!(
            parse(&format!(r#""ms": {MAX_POSITION_MS}"#)),
            Some(Duration::from_millis(MAX_POSITION_MS))
        );
        // At or past the end of the track.
        assert_eq!(parse(r#""ms": 60000, "duration_ms": 60000"#), None);
        assert_eq!(parse(r#""ms": 90000, "duration_ms": 60000"#), None);
        assert_eq!(parse(r#""ms": 59000, "duration_ms": "long""#), None);
        assert_eq!(
            parse(r#""ms": 59000, "duration_ms": 60000"#),
            Some(Duration::from_millis(59_000))
        );
    }

    #[test]
    fn session_keys_this_build_does_not_know_are_saved_as_they_were() {
        let text = r#"{
            "queue": ["/a.flac"],
            "queue_path_bytes": {"0": "2f61"},
            "current_path_bytes": "2f61",
            "future_flag": true,
            "future_settings": {"zoom": [1, 2, 3], "name": "x"},
            "repeat_mode": "all"
        }"#;
        let mut session = parse_session_text(text).expect("parse session text");
        assert_eq!(session.unknown_keys.len(), 2);
        session.shuffle_enabled = true;

        let saved = format_session_text(&session);
        let value: serde_json::Value = serde_json::from_str(&saved).expect("json");
        assert_eq!(value["future_flag"], serde_json::json!(true));
        assert_eq!(
            value["future_settings"],
            serde_json::json!({"zoom": [1, 2, 3], "name": "x"})
        );
        assert_eq!(value["repeat_mode"], "all");
        assert_eq!(value["shuffle"], true);
        // Keys this build writes only when it needs them do not come back
        // from the file read.
        assert!(value.get("queue_path_bytes").is_none(), "{saved}");
        assert!(value.get("current_path_bytes").is_none(), "{saved}");
        // Loading and saving again keeps them once, unchanged.
        let again = parse_session_text(&saved).expect("parse session text");
        assert_eq!(again, session);
        assert_eq!(format_session_text(&again), saved);
    }

    #[test]
    fn the_position_alone_of_a_playing_track_is_saved_every_interval() {
        let saved = SessionSnapshot {
            queue: [p("/a.flac")].into(),
            current_queue_index: Some(0),
            current_path: Some(p("/a.flac")),
            position: at(10_000),
            ..SessionSnapshot::default()
        };
        let later = SessionSnapshot {
            position: at(12_000),
            // An edit undone before the check leaves the same paths.
            queue: [p("/a.flac")].into(),
            ..saved.clone()
        };
        let soon = Duration::from_secs(2);
        assert!(session_save_due(None, &saved, true, soon));
        assert!(!session_save_due(Some(&saved), &saved, false, soon));
        // While it plays, only once the interval has passed.
        assert!(!session_save_due(Some(&saved), &later, true, soon));
        assert!(session_save_due(
            Some(&saved),
            &later,
            true,
            PLAYING_POSITION_SAVE_INTERVAL
        ));
        // Paused, seeked while paused, or stopped: at once.
        assert!(session_save_due(Some(&saved), &later, false, soon));
        let stopped = SessionSnapshot {
            position: None,
            ..saved.clone()
        };
        assert!(session_save_due(Some(&saved), &stopped, false, soon));
        // Anything else is saved at once, also while playing.
        for changed in [
            SessionSnapshot {
                repeat_mode: RepeatMode::All,
                ..later.clone()
            },
            SessionSnapshot {
                shuffle_enabled: true,
                ..later.clone()
            },
            SessionSnapshot {
                current_queue_index: None,
                ..later.clone()
            },
            SessionSnapshot {
                queue: [p("/a.flac"), p("/b.flac")].into(),
                ..later.clone()
            },
        ] {
            assert!(session_save_due(Some(&saved), &changed, true, soon));
        }
    }

    fn state_at(position: Duration, playback_state: PlaybackState) -> BridgeState {
        BridgeState {
            queue: vec![p("/a.flac"), p("/b.flac")],
            playback_preferences: PlaybackPreferences {
                repeat_mode: RepeatMode::One,
                shuffle_enabled: true,
            },
            playback: crate::playback::PlaybackSnapshot {
                current: Some(p("/b.flac")),
                current_queue_index: Some(1),
                current_file: Some(stamp()),
                position,
                state: playback_state,
                ..crate::playback::PlaybackSnapshot::default()
            },
            ..BridgeState::default()
        }
    }

    #[test]
    fn a_position_only_save_check_allocates_independently_of_queue_length() {
        use crate::test_alloc::{allocated_bytes, allocations};

        let measure = |rows| {
            let mut state = state_at(Duration::from_secs(5), PlaybackState::Playing);
            state.queue.resize(rows, p("/other.flac"));
            state.queue_sync.set_play_next((0..rows).collect());
            let saved = session_snapshot_for_state(&state);
            // A refresh changes the details displayed, but no paths or marks.
            state.refresh_queue_rows();
            state.playback.position += Duration::from_secs(2);
            let count = allocations();
            let bytes = allocated_bytes();
            let next = session_snapshot_for_state(&state);
            assert!(!session_save_due(
                Some(&saved),
                &next,
                true,
                Duration::from_secs(2)
            ));
            (allocations() - count, allocated_bytes() - bytes)
        };
        assert_eq!(measure(2), measure(100_000));
    }

    #[test]
    fn the_session_saves_repeat_shuffle_and_the_position_of_a_paused_or_playing_track() {
        let secs = Duration::from_secs;
        for playback_state in [PlaybackState::Playing, PlaybackState::Paused] {
            let session = session_snapshot_for_state(&state_at(secs(42), playback_state));
            assert_eq!(session.repeat_mode, RepeatMode::One);
            assert!(session.shuffle_enabled);
            assert_eq!(session.position, at(42_000));
        }
        // A stopped track starts from its beginning, and so does one at it.
        let stopped = session_snapshot_for_state(&state_at(secs(42), PlaybackState::Stopped));
        assert_eq!(stopped.position, None);
        let at_start = session_snapshot_for_state(&state_at(secs(0), PlaybackState::Paused));
        assert_eq!(at_start.position, None);
        // Without the stamp of its file, the position could not be checked.
        let mut unstamped = state_at(secs(42), PlaybackState::Paused);
        unstamped.playback.current_file = None;
        assert_eq!(session_snapshot_for_state(&unstamped).position, None);
        // Nor without its track in the queue.
        let mut gone = state_at(secs(42), PlaybackState::Paused);
        gone.queue.pop();
        assert_eq!(session_snapshot_for_state(&gone).position, None);
    }

    /// The commands that restoring `session` sends to the engine.
    fn restore_commands(session: &SessionSnapshot) -> (BridgeState, Vec<PlaybackCommand>) {
        let (tx, rx) = crossbeam_channel::unbounded();
        let playback = PlaybackEngine::from_command_sender(tx);
        let mut state = BridgeState::default();
        apply_session_restore(&mut state, &playback, Some(session));
        (state, rx.try_iter().collect())
    }

    #[test]
    fn a_restored_session_sets_repeat_and_shuffle_and_cues_the_track_without_playing() {
        let session = SessionSnapshot {
            queue: [p("/a.flac"), p("/b.flac")].into(),
            current_queue_index: Some(1),
            current_path: Some(p("/b.flac")),
            repeat_mode: RepeatMode::All,
            shuffle_enabled: true,
            position: at(61_500),
            ..SessionSnapshot::default()
        };
        let (state, commands) = restore_commands(&session);
        assert_eq!(state.playback.repeat_mode, RepeatMode::All);
        assert!(state.playback.shuffle_enabled);
        let saved = session_snapshot_for_state(&state);
        assert_eq!(saved.repeat_mode, RepeatMode::All);
        assert!(saved.shuffle_enabled);
        let summary: Vec<String> = commands.iter().map(|c| format!("{c:?}")).collect();
        assert!(
            matches!(
                commands.as_slice(),
                [
                    PlaybackCommand::SetRepeatMode(RepeatMode::All),
                    PlaybackCommand::SetShuffle(true),
                    PlaybackCommand::LoadQueueAt { paths, current: 1 },
                    PlaybackCommand::Cue { position, expected },
                ] if paths.as_slice() == session.queue.as_ref()
                    && *position == Duration::from_millis(61_500)
                    && *expected == stamp()
            ),
            "{summary:?}"
        );
        assert!(!commands
            .iter()
            .any(|command| matches!(command, PlaybackCommand::Play)));

        // Repeat and shuffle come back with an empty queue too.
        let (state, commands) = restore_commands(&SessionSnapshot {
            repeat_mode: RepeatMode::One,
            ..SessionSnapshot::default()
        });
        assert_eq!(state.playback.repeat_mode, RepeatMode::One);
        assert!(matches!(
            commands.as_slice(),
            [
                PlaybackCommand::SetRepeatMode(RepeatMode::One),
                PlaybackCommand::SetShuffle(false)
            ]
        ));
    }

    #[test]
    fn the_rows_marked_to_play_next_are_saved_and_marked_again_after_the_current_row() {
        // The queue holds a file twice; the marks name rows, so only the
        // row that was marked comes back marked.
        let queue = vec![p("/a.flac"), p("/b.flac"), p("/a.flac")];
        let mut state = BridgeState::default();
        state.queue.clone_from(&queue);
        state.queue_sync.set_play_next(vec![2, 1].into());
        let saved = session_snapshot_for_state(&state);
        assert_eq!(*saved.play_next, [2, 1]);
        let text = format_session_text(&saved);
        assert!(text.contains("\"play_next\""), "{text}");
        let parsed = parse_session_text(&text).expect("parse session text");
        assert_eq!(*parsed.play_next, [2, 1]);
        // A change of the marks alone is saved.
        let unmarked = SessionSnapshot {
            play_next: Arc::default(),
            ..saved.clone()
        };
        assert!(session_save_due(
            Some(&unmarked),
            &saved,
            false,
            Duration::ZERO
        ));
        // Without marks, the session has no such key, and reads as none.
        assert!(!format_session_text(&unmarked).contains("play_next"));

        // The current row is set before the marks, which may include it, and
        // rows past the queue are left out.
        let session = SessionSnapshot {
            queue: queue.into(),
            current_queue_index: Some(1),
            current_path: Some(p("/b.flac")),
            play_next: [1, 7, 2, 1].into(),
            ..SessionSnapshot::default()
        };
        let (state, commands) = restore_commands(&session);
        let summary: Vec<String> = commands.iter().map(|c| format!("{c:?}")).collect();
        assert!(
            matches!(
                commands.as_slice(),
                [
                    PlaybackCommand::SetRepeatMode(_),
                    PlaybackCommand::SetShuffle(_),
                    PlaybackCommand::LoadQueueAt { current: 1, .. },
                    PlaybackCommand::SetPlayNext(rows),
                ] if *rows == vec![1, 2]
            ),
            "{summary:?}"
        );
        assert_eq!(*state.queue_sync.play_next(), [1, 2]);
        // None saved: no command.
        let (_, commands) = restore_commands(&SessionSnapshot {
            play_next: [9].into(),
            ..session
        });
        assert!(!commands
            .iter()
            .any(|command| matches!(command, PlaybackCommand::SetPlayNext(_))));
    }

    #[test]
    fn a_position_saved_for_another_track_is_not_restored() {
        // The saved row holds another file than the position was saved for.
        let session = SessionSnapshot {
            queue: [p("/a.flac"), p("/b.flac")].into(),
            current_queue_index: Some(0),
            current_path: Some(p("/b.flac")),
            position: at(61_500),
            ..SessionSnapshot::default()
        };
        let (_, commands) = restore_commands(&session);
        assert!(matches!(
            commands.last(),
            Some(PlaybackCommand::LoadQueueAt { current: 0, .. })
        ));
        assert!(!commands
            .iter()
            .any(|command| matches!(command, PlaybackCommand::Cue { .. })));
    }

    #[test]
    fn session_parse_rejects_missing_queue_array() {
        assert!(parse_session_text(r#"{"selected_queue_index":1}"#).is_none());
        assert!(parse_session_text(r#"{"queue":false}"#).is_none());
    }

    #[test]
    fn resolve_session_current_index_prefers_a_valid_index_to_the_path() {
        let queue = vec![p("/a.flac"), p("/b.flac"), p("/c.flac")];
        let resolve =
            |index, path: &str| resolve_session_current_index(&queue, index, Some(&p(path)));
        assert_eq!(resolve(Some(2), "/a.flac"), Some(2));
        // Without an index, or with one out of the queue, the path tells.
        assert_eq!(resolve(None, "/b.flac"), Some(1));
        assert_eq!(resolve(Some(9), "/c.flac"), Some(2));
    }
}
