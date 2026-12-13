// SPDX-License-Identifier: GPL-3.0-or-later

//! Save the displayed queue without changing it or consulting playback order.

use std::fs;
use std::path::{Path, PathBuf};

use crossbeam_channel::Sender;

use super::{try_send_event, BridgeEvent, BridgeState};
use crate::{panic_guard, safe_save, worker_thread};

#[derive(Debug, Clone)]
pub enum PlaylistSaveError {
    QueueChanged,
    Write(String),
}

/// The window allows one export at a time. Shutdown can wait for the last one.
pub(super) fn start(
    state: &BridgeState,
    revision: u64,
    path: PathBuf,
    events: &Sender<BridgeEvent>,
) -> Option<worker_thread::JoinableThread> {
    if revision != state.queue_sync.revision() || state.queue.is_empty() {
        let result = Err(PlaylistSaveError::QueueChanged);
        let _ = try_send_event(events, BridgeEvent::PlaylistSaved(result));
        return None;
    }
    let queue = state.queue.clone();
    let tx = events.clone();
    worker_thread::spawn_joinable("playlist-export", move || {
        let result = panic_guard::catch("playlist export", || save(&path, &queue))
            .flatten()
            .map_err(PlaylistSaveError::Write);
        let _ = try_send_event(&tx, BridgeEvent::PlaylistSaved(result));
    })
    .inspect_err(|error| {
        let result = Err(PlaylistSaveError::Write(error.to_string()));
        let _ = try_send_event(events, BridgeEvent::PlaylistSaved(result));
    })
    .ok()
}

pub(super) fn save(path: &Path, queue: &[PathBuf]) -> Result<(), String> {
    if !path.is_absolute()
        || !path
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("m3u8"))
    {
        return Err("expected an absolute .m3u8 destination".into());
    }
    let parent = path.parent().ok_or("missing playlist directory")?;
    // A track may name the same folder through the link the user chose
    // or through its resolved path, as imported playlist entries do.
    let resolved = parent.canonicalize().map_err(|error| error.to_string())?;
    let mut text = String::from("#EXTM3U\n");
    for track in queue {
        let absolute = std::path::absolute(track).map_err(|error| error.to_string())?;
        let entry = absolute
            .strip_prefix(parent)
            .or_else(|_| absolute.strip_prefix(&resolved))
            .unwrap_or(&absolute);
        if let Some(line) = entry
            .to_str()
            .filter(|s| !s.contains(['\r', '\n']) && s.trim_end() == *s)
        {
            // Don't let a filename become a comment, URL or trimmed entry.
            if entry.is_relative()
                && (line.starts_with(['#', '\u{feff}'])
                    || line.trim_start() != line
                    || line.contains(':'))
            {
                text.push_str("./");
            }
            text.push_str(line);
        } else {
            // Local URLs round-trip line breaks and non-UTF-8 filename bytes.
            let url = url::Url::from_file_path(&absolute).map_err(|()| "invalid track path")?;
            text.push_str(url.as_str());
        }
        text.push('\n');
    }
    match fs::symlink_metadata(path) {
        Ok(meta) if meta.is_file() => safe_save::replace_file(path, text.as_bytes()),
        Ok(_) => Err("the destination is not a regular file".into()),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
            safe_save::create_file(path, text.as_bytes())
        }
        Err(error) => Err(error.to_string()),
    }
}
