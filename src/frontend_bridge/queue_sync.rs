// SPDX-License-Identifier: GPL-3.0-or-later

//! Queue revisions: the edits the UI has not been sent yet, and the
//! remapping of commands the UI issued against an older queue.
//!
//! Every change to the queue's rows advances the revision. Snapshots carry
//! the edits since the previous snapshot, or the whole queue when that is
//! smaller or the UI needs it. The UI sends index-based commands with the
//! revision its rows show; [`QueueSync::resolve`] carries them across the
//! edits made since, so they act on the rows the user saw.
//!
//! The selected row travels with queue updates. A change to it, or a
//! selection command answered with no change, sends an update without edits.
//!
//! The engine's rows lag the bridge's until it applies the edits it is
//! sent. [`QueueSync::engine_revision`] tells which revision the rows of
//! one of its reports are at, so they can be followed to the rows now.

use std::collections::{HashMap, VecDeque};
use std::path::PathBuf;
use std::sync::{Arc, OnceLock};
use std::time::Duration;

use super::{BridgeQueueCommand, RowsMove};

/// A change to the queue's rows, in the order the bridge made them.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum QueueEdit {
    /// `paths` were inserted before row `at`.
    Insert { at: usize, paths: Vec<PathBuf> },
    /// The rows at these indices, ascending and distinct, were removed.
    Remove(Vec<usize>),
    /// The row at `from` was taken out and put back at `to`.
    Move { from: usize, to: usize },
    /// The `count` rows from `from` on were taken out and put back, in
    /// their order, from `to` on.
    MoveRows {
        from: usize,
        count: usize,
        to: usize,
    },
    /// These rows hold new paths, such as after a rename.
    SetPaths(Vec<(usize, PathBuf)>),
    /// The details shown for any row may have changed.
    Refresh,
}

impl QueueEdit {
    /// Apply the edit to `paths`. Returns false, leaving `paths` as it was,
    /// if the edit does not fit them.
    #[cfg(test)]
    pub(crate) fn apply_to(&self, paths: &mut Vec<PathBuf>) -> bool {
        match self {
            Self::Insert {
                at,
                paths: inserted,
            } => {
                if *at > paths.len() {
                    return false;
                }
                paths.splice(*at..*at, inserted.iter().cloned());
            }
            Self::Remove(indices) => {
                if indices.last().is_some_and(|last| *last >= paths.len()) {
                    return false;
                }
                for index in indices.iter().rev() {
                    paths.remove(*index);
                }
            }
            Self::Move { from, to } => {
                if *from >= paths.len() || *to >= paths.len() {
                    return false;
                }
                let path = paths.remove(*from);
                paths.insert(*to, path);
            }
            Self::MoveRows { from, count, to } => {
                if from + count > paths.len() || to + count > paths.len() {
                    return false;
                }
                let moved: Vec<PathBuf> = paths.drain(*from..*from + *count).collect();
                paths.splice(*to..*to, moved);
            }
            Self::SetPaths(renamed) => {
                if renamed.iter().any(|(index, _)| *index >= paths.len()) {
                    return false;
                }
                for (index, path) in renamed {
                    paths[*index].clone_from(path);
                }
            }
            Self::Refresh => {}
        }
        true
    }

    /// How many rows the edit sends to the UI, to weigh it against the
    /// whole queue.
    fn weight(&self) -> usize {
        match self {
            Self::Insert { paths, .. } => paths.len(),
            Self::Remove(indices) => indices.len(),
            Self::SetPaths(renamed) => renamed.len(),
            Self::Move { .. } | Self::MoveRows { .. } | Self::Refresh => 1,
        }
    }
}

/// The queue changes a snapshot carries.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum QueueUpdate {
    /// The whole queue.
    Full(Vec<PathBuf>),
    /// The edits made since `base_revision`, the revision of the update
    /// sent before this one.
    Edits {
        base_revision: u64,
        edits: Vec<QueueEdit>,
    },
}

impl QueueUpdate {
    /// Apply the update to `paths`, the queue at the previous update.
    /// Returns false if it does not fit them.
    #[cfg(test)]
    pub(crate) fn apply_to(&self, paths: &mut Vec<PathBuf>) -> bool {
        match self {
            Self::Full(queue) => {
                paths.clone_from(queue);
                true
            }
            Self::Edits { edits, .. } => edits.iter().all(|edit| edit.apply_to(paths)),
        }
    }
}

/// Below this many rows, edits always travel as edits: the whole queue
/// would not be much smaller.
const MIN_FULL_FALLBACK_ROWS: usize = 256;

/// The edits the journal keeps for remapping stale commands, and the
/// removed indices they may hold in all. A command older than the journal
/// is refused.
const MAX_JOURNAL_EDITS: usize = 1024;
const MAX_JOURNAL_INDICES: usize = 1 << 16;

/// Shown when the UI sends a command against a queue too old to remap.
pub(super) const STALE_QUEUE_COMMAND_MESSAGE: &str =
    "The queue changed before your edit reached it, so nothing was changed. Try again.";
const PLAY_REMOVED_ROW_MESSAGE: &str = "The track you chose to play is no longer in the queue.";
const MOVE_REMOVED_ROW_MESSAGE: &str =
    "The queue changed before the track could be moved, so it was not moved.";
const MOVE_REMOVED_TARGET_MESSAGE: &str =
    "The queue changed before the tracks could be moved, so they were not moved.";

#[derive(Debug, Clone, PartialEq, Eq)]
enum Pending {
    None,
    Full,
    Edits {
        edits: Vec<QueueEdit>,
        weight: usize,
    },
}

/// How a structural edit moves rows, for remapping stale indices.
#[derive(Debug, Clone)]
enum RowMap {
    Insert {
        at: usize,
        count: usize,
    },
    Remove(Vec<usize>),
    Move {
        from: usize,
        to: usize,
    },
    MoveRows {
        from: usize,
        count: usize,
        to: usize,
    },
    /// Every row was replaced.
    Reset,
}

impl RowMap {
    /// Where the row at `index` before the edit is after it, if it is
    /// still in the queue.
    fn map(&self, index: usize) -> Option<usize> {
        match self {
            Self::Insert { at, count } => Some(if index >= *at { index + count } else { index }),
            Self::Remove(indices) => match indices.binary_search(&index) {
                Ok(_) => None,
                Err(removed_before) => Some(index - removed_before),
            },
            Self::Move { from, to } => Some(if index == *from {
                *to
            } else if *from < index && index <= *to {
                index - 1
            } else if *to <= index && index < *from {
                index + 1
            } else {
                index
            }),
            Self::MoveRows { from, count, to } => Some(if (*from..from + count).contains(&index) {
                to + (index - from)
            } else {
                let index = if index >= from + count {
                    index - count
                } else {
                    index
                };
                if index >= *to {
                    index + count
                } else {
                    index
                }
            }),
            Self::Reset => None,
        }
    }

    /// Where the gap before the row at `gap` before the edit is after it,
    /// which is where rows dropped there go: before that row wherever it
    /// went. The gap before a removed row closes up where it was, and the
    /// gap after the last row stays there.
    fn map_gap(&self, gap: usize) -> Option<usize> {
        match self {
            Self::Remove(indices) => Some(gap - indices.partition_point(|index| *index < gap)),
            _ => self.map(gap),
        }
    }

    fn indices(&self) -> usize {
        match self {
            Self::Remove(indices) => indices.len(),
            _ => 1,
        }
    }
}

/// The queue's revision, the changes not yet sent to the UI, and the
/// journal of recent structural edits.
#[derive(Debug, Clone)]
pub(super) struct QueueSync {
    /// Only rows whose selected soundtrack overrides the library duration.
    pub(super) audio_lengths: Arc<HashMap<usize, Duration>>,
    /// The paths shared by session saves until a row or path changes.
    /// A details refresh advances the UI revision but keeps these valid.
    session_paths: OnceLock<Arc<[PathBuf]>>,
    revision: u64,
    sent_revision: u64,
    pending: Pending,
    /// Structural edits with the revision each produced, oldest first.
    journal: VecDeque<(u64, RowMap)>,
    journal_indices: usize,
    /// Commands issued at a revision below this predate the journal.
    journal_floor: u64,
    /// The serial of the last selection command the UI sent that the bridge
    /// has handled.
    selection_serial: u64,
    /// The selected row and the serial the last update sent to the UI had.
    sent_selection: (Option<usize>, u64),
    /// The rows marked to play next, as the engine last reported them,
    /// carried across the edits the bridge made since.
    play_next: Arc<[usize]>,
    /// For the edits sent to the engine that it has not reported applying,
    /// oldest first: the number of edits sent with it, as
    /// [`crate::playback::PlaybackSnapshot::queue_commands`] counts them,
    /// and the revision the engine's rows are at once it applies it. Only
    /// an edit sent at another revision than the one before has an entry.
    engine_edits: VecDeque<(u64, u64)>,
    /// The revision the engine's rows were at when it last reported, or 0
    /// when it is too old to follow.
    engine_revision: u64,
}

impl Default for QueueSync {
    /// The UI has no queue yet: the first snapshot sends it whole. Its
    /// revision is 1, so the UI's 0 means it has none.
    fn default() -> Self {
        Self {
            audio_lengths: Arc::default(),
            session_paths: OnceLock::new(),
            revision: 1,
            sent_revision: 0,
            pending: Pending::Full,
            journal: VecDeque::new(),
            journal_indices: 0,
            journal_floor: 1,
            selection_serial: 0,
            sent_selection: (None, 0),
            play_next: Arc::default(),
            engine_edits: VecDeque::new(),
            engine_revision: 1,
        }
    }
}

impl QueueSync {
    pub(super) fn revision(&self) -> u64 {
        self.revision
    }

    pub(super) fn session_paths(&self, queue: &[PathBuf]) -> Arc<[PathBuf]> {
        Arc::clone(self.session_paths.get_or_init(|| queue.into()))
    }

    pub(super) fn selection_serial(&self) -> u64 {
        self.selection_serial
    }

    /// Note that the bridge handled the selection command numbered `serial`,
    /// whatever became of it. The UI holds the row it chose until it hears
    /// so.
    pub(super) fn answer_selection(&mut self, serial: u64) {
        self.selection_serial = serial;
    }

    /// Note `edit`, which left `queue_len` rows in the queue.
    pub(super) fn record(&mut self, edit: QueueEdit, queue_len: usize) {
        self.revision += 1;
        if !matches!(edit, QueueEdit::Refresh) {
            self.session_paths.take();
        }
        let row_map = match &edit {
            QueueEdit::Insert { at, paths } => Some(RowMap::Insert {
                at: *at,
                count: paths.len(),
            }),
            QueueEdit::Remove(indices) => Some(RowMap::Remove(indices.clone())),
            QueueEdit::Move { from, to } => Some(RowMap::Move {
                from: *from,
                to: *to,
            }),
            QueueEdit::MoveRows { from, count, to } => Some(RowMap::MoveRows {
                from: *from,
                count: *count,
                to: *to,
            }),
            QueueEdit::SetPaths(_) | QueueEdit::Refresh => None,
        };
        if let Some(row_map) = row_map {
            if !self.play_next.is_empty() {
                self.play_next = self
                    .play_next
                    .iter()
                    .filter_map(|row| row_map.map(*row))
                    .collect();
            }
            self.push_journal(row_map);
        }
        match &mut self.pending {
            Pending::Full => {}
            Pending::None => {
                let weight = edit.weight();
                self.pending = Pending::Edits {
                    edits: vec![edit],
                    weight,
                };
            }
            Pending::Edits { edits, weight } => {
                // One refresh covers any number in a row.
                if edit == QueueEdit::Refresh && edits.last() == Some(&QueueEdit::Refresh) {
                    return;
                }
                *weight += edit.weight();
                edits.push(edit);
                if *weight > queue_len.max(MIN_FULL_FALLBACK_ROWS) {
                    self.pending = Pending::Full;
                }
            }
        }
    }

    /// Note that every row was replaced.
    pub(super) fn reset(&mut self) {
        self.revision += 1;
        self.session_paths.take();
        // No command can be carried across a reset, so older edits are of
        // no further use.
        self.journal.clear();
        self.journal_indices = 0;
        self.push_journal(RowMap::Reset);
        self.pending = Pending::Full;
        self.play_next = Arc::default();
    }

    /// A reorder too large to journal still carries each occurrence's
    /// selected soundtrack to its new row.
    pub(super) fn record_full_reorder(&mut self, positions: &[usize]) {
        let lengths = std::mem::take(&mut self.audio_lengths);
        self.reset();
        if !lengths.is_empty() {
            self.audio_lengths = Arc::new(
                lengths
                    .iter()
                    .filter_map(|(&row, &length)| Some((*positions.get(row)?, length)))
                    .collect(),
            );
        }
    }

    /// The rows marked to play next, in the order they play.
    pub(super) fn play_next(&self) -> Arc<[usize]> {
        Arc::clone(&self.play_next)
    }

    /// Note that `rows` of the queue now are marked to play next, in this
    /// order: the engine's report, or what an edit the engine is sent
    /// leaves. Edits recorded later carry them along.
    pub(super) fn set_play_next(&mut self, rows: Arc<[usize]>) {
        self.play_next = rows;
    }

    /// Send the whole queue with the next snapshot, for a UI that lost
    /// track of it.
    pub(super) fn request_full(&mut self) {
        self.pending = Pending::Full;
    }

    #[cfg(test)]
    pub(super) fn has_pending(&self) -> bool {
        self.pending != Pending::None
    }

    /// The update the next snapshot carries, if the UI's queue, or its
    /// selection given that `selected` is the selected row, is behind.
    pub(super) fn update(&self, queue: &[PathBuf], selected: Option<usize>) -> Option<QueueUpdate> {
        match &self.pending {
            Pending::None => {
                (self.sent_selection != (selected, self.selection_serial)).then(|| {
                    QueueUpdate::Edits {
                        base_revision: self.sent_revision,
                        edits: Vec::new(),
                    }
                })
            }
            Pending::Full => Some(QueueUpdate::Full(queue.to_vec())),
            Pending::Edits { edits, .. } => Some(QueueUpdate::Edits {
                base_revision: self.sent_revision,
                edits: edits.clone(),
            }),
        }
    }

    /// Note that a snapshot with [`Self::update`] and the selected row
    /// `selected` reached the relay.
    pub(super) fn mark_sent(&mut self, selected: Option<usize>) {
        self.sent_revision = self.revision;
        self.sent_selection = (selected, self.selection_serial);
        self.pending = Pending::None;
    }

    fn push_journal(&mut self, row_map: RowMap) {
        if !self.audio_lengths.is_empty() {
            self.audio_lengths = Arc::new(
                self.audio_lengths
                    .iter()
                    .filter_map(|(&i, &d)| row_map.map(i).map(|row| (row, d)))
                    .collect(),
            );
        }
        self.journal_indices += row_map.indices();
        self.journal.push_back((self.revision, row_map));
        while self.journal.len() > MAX_JOURNAL_EDITS || self.journal_indices > MAX_JOURNAL_INDICES {
            let Some((revision, dropped)) = self.journal.pop_front() else {
                break;
            };
            self.journal_indices -= dropped.indices();
            self.journal_floor = self.journal_floor.max(revision);
        }
    }

    /// Where the row at `index` at `revision` is now, if it is still in
    /// the queue and the journal reaches back to `revision`.
    pub(super) fn follow(&self, revision: u64, index: usize) -> Option<usize> {
        if revision > self.revision || revision < self.journal_floor {
            return None;
        }
        self.map_index(revision, index)
    }

    /// Note that the engine was sent an edit of the queue's rows or marks,
    /// the `sent`th it is sent, which leaves its rows at the revision now.
    pub(super) fn sent_to_engine(&mut self, sent: u64) {
        let last = self
            .engine_edits
            .back()
            .map_or(self.engine_revision, |(_, revision)| *revision);
        if last == self.revision {
            return;
        }
        self.engine_edits.push_back((sent, self.revision));
        // The rows of a report from before an edit the journal no longer
        // reaches cannot be followed, whichever edit it is from.
        while self.engine_edits.len() > MAX_JOURNAL_EDITS
            || self
                .engine_edits
                .front()
                .is_some_and(|(_, revision)| *revision < self.journal_floor)
        {
            self.engine_edits.pop_front();
            self.engine_revision = 0;
        }
    }

    /// The revision the rows of the engine's report are at, given that the
    /// engine had applied `applied` of the edits sent to it; see
    /// [`Self::sent_to_engine`]. The engine reports in order, so later
    /// reports are at this revision or a newer one. [`Self::follow`] takes
    /// its rows to the rows now.
    pub(super) fn engine_revision(&mut self, applied: u64) -> u64 {
        while let Some((_, revision)) = self
            .engine_edits
            .front()
            .filter(|(sent, _)| *sent <= applied)
        {
            self.engine_revision = *revision;
            self.engine_edits.pop_front();
        }
        self.engine_revision
    }

    /// Where the gap before row `gap` at `revision` is now, for rows to be
    /// inserted there, if the journal reaches back to `revision`.
    pub(super) fn follow_gap(&self, revision: u64, gap: usize) -> Option<usize> {
        if revision > self.revision || revision < self.journal_floor {
            return None;
        }
        self.journal
            .iter()
            .filter(|(edit_revision, _)| *edit_revision > revision)
            .try_fold(gap, |gap, (_, row_map)| row_map.map_gap(gap))
    }

    /// Where the row at `index` at `revision` is now, if it is still in
    /// the queue.
    fn map_index(&self, revision: u64, index: usize) -> Option<usize> {
        self.journal
            .iter()
            .filter(|(edit_revision, _)| *edit_revision > revision)
            .try_fold(index, |index, (_, row_map)| row_map.map(index))
    }

    /// The command `command`, issued against the queue at `revision`, as
    /// it applies to the queue now. `Ok(None)` drops it without a word: its
    /// rows are gone, which is what removing them wanted, or it only
    /// selected a row. `Err` holds what to tell the user.
    pub(super) fn resolve(
        &self,
        revision: u64,
        command: BridgeQueueCommand,
    ) -> Result<Option<BridgeQueueCommand>, String> {
        if revision == self.revision {
            return Ok(Some(command));
        }
        if revision > self.revision || revision < self.journal_floor {
            return match command {
                BridgeQueueCommand::Select(_) => Ok(None),
                _ => Err(STALE_QUEUE_COMMAND_MESSAGE.to_string()),
            };
        }
        let map = |index| self.map_index(revision, index);
        Ok(Some(match command {
            BridgeQueueCommand::PlayAt(index) => {
                BridgeQueueCommand::PlayAt(map(index).ok_or(PLAY_REMOVED_ROW_MESSAGE)?)
            }
            BridgeQueueCommand::JumpTo(index) => {
                BridgeQueueCommand::JumpTo(map(index).ok_or(PLAY_REMOVED_ROW_MESSAGE)?)
            }
            BridgeQueueCommand::Select(Some(index)) => match map(index) {
                Some(index) => BridgeQueueCommand::Select(Some(index)),
                None => return Ok(None),
            },
            BridgeQueueCommand::Remove(index) => match map(index) {
                Some(index) => BridgeQueueCommand::Remove(index),
                None => return Ok(None),
            },
            BridgeQueueCommand::RemoveMany(indices) => {
                let indices: Vec<usize> = indices.into_iter().filter_map(map).collect();
                if indices.is_empty() {
                    return Ok(None);
                }
                BridgeQueueCommand::RemoveMany(indices)
            }
            BridgeQueueCommand::TogglePlayNext(rows) => {
                let rows: Vec<usize> = rows.into_iter().filter_map(map).collect();
                if rows.is_empty() {
                    return Ok(None);
                }
                BridgeQueueCommand::TogglePlayNext(rows)
            }
            BridgeQueueCommand::Move { from, to } => {
                let Some(moved_to) = self.map_move(revision, from, to) else {
                    return Err(MOVE_REMOVED_ROW_MESSAGE.to_string());
                };
                if moved_to.0 == moved_to.1 {
                    return Ok(None);
                }
                BridgeQueueCommand::Move {
                    from: moved_to.0,
                    to: moved_to.1,
                }
            }
            BridgeQueueCommand::MoveRows { rows, to } => {
                let rows: Vec<usize> = rows.into_iter().filter_map(map).collect();
                if rows.is_empty() {
                    return Ok(None);
                }
                let to = match to {
                    RowsMove::Before(gap) => RowsMove::Before(
                        self.follow_gap(revision, gap)
                            .ok_or(MOVE_REMOVED_TARGET_MESSAGE)?,
                    ),
                    other => other,
                };
                BridgeQueueCommand::MoveRows { rows, to }
            }
            other => other,
        }))
    }

    /// A move of the row at `from` to `to`, issued at `revision`, as a move
    /// in the queue now. The row lands next to the row that was at `to`:
    /// after it when it moved down, before it when it moved up.
    fn map_move(&self, revision: u64, from: usize, to: usize) -> Option<(usize, usize)> {
        let new_from = self.map_index(revision, from)?;
        let anchor = self.map_index(revision, to)?;
        let after_anchor = from < to;
        let new_to = match (after_anchor, new_from < anchor) {
            (true, true) | (false, false) => anchor,
            (true, false) => anchor + 1,
            (false, true) => anchor - 1,
        };
        Some((new_from, new_to))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn p(path: &str) -> PathBuf {
        PathBuf::from(path)
    }

    fn sent() -> QueueSync {
        let mut sync = QueueSync::default();
        sync.mark_sent(None);
        sync
    }

    #[test]
    fn a_selection_goes_out_as_an_update_without_edits() {
        let mut sync = sent();
        let no_edits = Some(QueueUpdate::Edits {
            base_revision: 1,
            edits: Vec::new(),
        });
        assert_eq!(sync.update(&[], None), None);

        // Another row is selected.
        assert_eq!(sync.update(&[], Some(1)), no_edits);
        sync.mark_sent(Some(1));
        assert_eq!(sync.update(&[], Some(1)), None);

        // A selection command changed nothing, and the UI waits for it.
        sync.answer_selection(1);
        assert_eq!(sync.selection_serial(), 1);
        assert_eq!(sync.update(&[], Some(1)), no_edits);
        sync.mark_sent(Some(1));
        assert_eq!(sync.update(&[], Some(1)), None);

        // The queue's revision stays, so no command needs carrying across.
        assert_eq!(sync.revision(), 1);
    }

    #[test]
    fn the_first_update_is_the_whole_queue_at_revision_one() {
        let mut sync = QueueSync::default();
        assert_eq!(sync.revision(), 1);
        let queue = vec![p("/a.flac")];
        assert_eq!(sync.update(&queue, None), Some(QueueUpdate::Full(queue)));
        sync.mark_sent(None);
        assert!(!sync.has_pending());
        assert_eq!(sync.update(&[], None), None);
    }

    #[test]
    fn each_edit_advances_the_revision_and_travels_since_the_last_update() {
        let mut sync = sent();
        let insert = QueueEdit::Insert {
            at: 0,
            paths: vec![p("/a.flac"), p("/b.flac")],
        };
        sync.record(insert.clone(), 2);
        sync.record(QueueEdit::Move { from: 0, to: 1 }, 2);
        assert_eq!(sync.revision(), 3);
        assert_eq!(
            sync.update(&[], None),
            Some(QueueUpdate::Edits {
                base_revision: 1,
                edits: vec![insert, QueueEdit::Move { from: 0, to: 1 }],
            })
        );
        sync.mark_sent(None);
        sync.record(QueueEdit::Remove(vec![1]), 1);
        assert_eq!(
            sync.update(&[], None),
            Some(QueueUpdate::Edits {
                base_revision: 3,
                edits: vec![QueueEdit::Remove(vec![1])],
            })
        );
    }

    #[test]
    fn refreshes_in_a_row_travel_once() {
        let mut sync = sent();
        sync.record(QueueEdit::Refresh, 3);
        sync.record(QueueEdit::Refresh, 3);
        assert_eq!(sync.revision(), 3);
        assert_eq!(
            sync.update(&[], None),
            Some(QueueUpdate::Edits {
                base_revision: 1,
                edits: vec![QueueEdit::Refresh],
            })
        );
    }

    #[test]
    fn edits_larger_than_the_queue_fall_back_to_the_whole_queue() {
        let mut sync = sent();
        let queue: Vec<PathBuf> = (0..1000).map(|i| p(&format!("/{i}.flac"))).collect();
        sync.record(
            QueueEdit::Insert {
                at: 0,
                paths: queue.clone(),
            },
            1000,
        );
        // One edit as large as the queue still travels as an edit.
        assert!(matches!(
            sync.update(&queue, None),
            Some(QueueUpdate::Edits { .. })
        ));
        sync.record(QueueEdit::Remove((0..999).collect()), 1);
        assert_eq!(
            sync.update(&queue[999..], None),
            Some(QueueUpdate::Full(queue[999..].to_vec()))
        );
        // A reset always sends the whole queue.
        sync.mark_sent(None);
        sync.reset();
        assert_eq!(sync.update(&[], None), Some(QueueUpdate::Full(Vec::new())));
    }

    #[test]
    fn a_full_resync_keeps_the_revision() {
        let mut sync = sent();
        sync.request_full();
        assert_eq!(sync.revision(), 1);
        assert_eq!(
            sync.update(&[p("/a.flac")], None),
            Some(QueueUpdate::Full(vec![p("/a.flac")]))
        );
    }

    #[test]
    fn edits_apply_to_paths_and_refuse_ones_that_do_not_fit() {
        let mut paths = vec![p("/a"), p("/b"), p("/c"), p("/d")];
        assert!(QueueEdit::Remove(vec![0, 2]).apply_to(&mut paths));
        assert_eq!(paths, vec![p("/b"), p("/d")]);
        assert!(QueueEdit::Insert {
            at: 1,
            paths: vec![p("/x")]
        }
        .apply_to(&mut paths));
        assert_eq!(paths, vec![p("/b"), p("/x"), p("/d")]);
        assert!(QueueEdit::Move { from: 2, to: 0 }.apply_to(&mut paths));
        assert_eq!(paths, vec![p("/d"), p("/b"), p("/x")]);
        assert!(QueueEdit::SetPaths(vec![(1, p("/y"))]).apply_to(&mut paths));
        assert_eq!(paths, vec![p("/d"), p("/y"), p("/x")]);
        for edit in [
            QueueEdit::Remove(vec![3]),
            QueueEdit::Insert {
                at: 4,
                paths: vec![p("/z")],
            },
            QueueEdit::Move { from: 0, to: 3 },
            QueueEdit::SetPaths(vec![(3, p("/z"))]),
        ] {
            assert!(!edit.apply_to(&mut paths), "{edit:?}");
            assert_eq!(paths, vec![p("/d"), p("/y"), p("/x")]);
        }
    }

    #[test]
    fn current_commands_pass_unchanged() {
        let sync = sent();
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::Remove(0)),
            Ok(Some(BridgeQueueCommand::Remove(0)))
        ));
    }

    #[test]
    fn stale_indices_follow_their_rows() {
        // [a, b, c, d] at revision 1.
        let mut sync = sent();
        // An import appends; another inserts at the top; d moves first.
        sync.record(
            QueueEdit::Insert {
                at: 4,
                paths: vec![p("/e")],
            },
            5,
        );
        sync.record(
            QueueEdit::Insert {
                at: 0,
                paths: vec![p("/x")],
            },
            6,
        );
        // [x, a, b, c, d, e] → [d, x, a, b, c, e]
        sync.record(QueueEdit::Move { from: 4, to: 0 }, 6);
        // Removing b: [d, x, a, c, e]
        sync.record(QueueEdit::Remove(vec![3]), 5);

        let resolve = |command| sync.resolve(1, command);
        assert!(matches!(
            resolve(BridgeQueueCommand::PlayAt(1)),
            Err(message) if message == PLAY_REMOVED_ROW_MESSAGE
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::PlayAt(3)),
            Ok(Some(BridgeQueueCommand::PlayAt(0)))
        ));
        // A row Find in Queue found plays where it is now, or not at all.
        assert!(matches!(
            resolve(BridgeQueueCommand::JumpTo(1)),
            Err(message) if message == PLAY_REMOVED_ROW_MESSAGE
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::JumpTo(3)),
            Ok(Some(BridgeQueueCommand::JumpTo(0)))
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::Select(Some(0))),
            Ok(Some(BridgeQueueCommand::Select(Some(2))))
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::Select(Some(1))),
            Ok(None)
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::Select(None)),
            Ok(Some(BridgeQueueCommand::Select(None)))
        ));
        assert!(matches!(resolve(BridgeQueueCommand::Remove(1)), Ok(None)));
        assert!(matches!(
            resolve(BridgeQueueCommand::RemoveMany(vec![3, 1, 2])),
            Ok(Some(BridgeQueueCommand::RemoveMany(indices))) if indices == vec![0, 3]
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::RemoveMany(vec![1])),
            Ok(None)
        ));
        // c up before a, which is at 2 now: [d, x, c, a, e].
        assert!(matches!(
            resolve(BridgeQueueCommand::Move { from: 2, to: 0 }),
            Ok(Some(BridgeQueueCommand::Move { from: 3, to: 2 }))
        ));
        // a down after d, which moved above it: [d, a, x, c, e].
        assert!(matches!(
            resolve(BridgeQueueCommand::Move { from: 0, to: 3 }),
            Ok(Some(BridgeQueueCommand::Move { from: 2, to: 1 }))
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::Move { from: 1, to: 0 }),
            Err(message) if message == MOVE_REMOVED_ROW_MESSAGE
        ));
        assert!(matches!(
            resolve(BridgeQueueCommand::Clear),
            Ok(Some(BridgeQueueCommand::Clear))
        ));
    }

    #[test]
    fn a_replaced_queue_drops_or_refuses_older_commands() {
        let mut sync = sent();
        sync.reset();
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::Remove(0)),
            Ok(None)
        ));
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::RemoveMany(vec![0, 1])),
            Ok(None)
        ));
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::Select(Some(0))),
            Ok(None)
        ));
        assert!(sync.resolve(1, BridgeQueueCommand::PlayAt(0)).is_err());
        assert!(sync
            .resolve(1, BridgeQueueCommand::Move { from: 0, to: 1 })
            .is_err());
        assert!(matches!(
            sync.resolve(2, BridgeQueueCommand::Remove(0)),
            Ok(Some(BridgeQueueCommand::Remove(0)))
        ));
    }

    #[test]
    fn commands_older_than_the_journal_are_refused() {
        let mut sync = sent();
        for _ in 0..=MAX_JOURNAL_EDITS {
            sync.record(QueueEdit::Move { from: 0, to: 1 }, 2);
        }
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::Remove(0)),
            Err(message) if message == STALE_QUEUE_COMMAND_MESSAGE
        ));
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::Select(Some(0))),
            Ok(None)
        ));
        let recent = sync.revision() - 1;
        assert!(matches!(
            sync.resolve(recent, BridgeQueueCommand::Remove(0)),
            Ok(Some(BridgeQueueCommand::Remove(1)))
        ));
        // A revision the bridge never had is refused too.
        assert!(sync
            .resolve(sync.revision() + 1, BridgeQueueCommand::Remove(0))
            .is_err());
    }

    #[test]
    fn refreshes_and_renames_keep_indices() {
        let mut sync = sent();
        sync.record(QueueEdit::Refresh, 2);
        sync.record(QueueEdit::SetPaths(vec![(1, p("/renamed"))]), 2);
        assert!(matches!(
            sync.resolve(1, BridgeQueueCommand::PlayAt(1)),
            Ok(Some(BridgeQueueCommand::PlayAt(1)))
        ));
    }

    #[test]
    fn row_moves_carry_stale_rows_and_drop_points_to_where_they_are_now() {
        let mut sync = sent();
        // [0 1 2 3 4 5] becomes [0 3 4 1 2 5]: rows 1 and 2 go after 4.
        sync.record(
            QueueEdit::MoveRows {
                from: 1,
                count: 2,
                to: 3,
            },
            6,
        );
        let rows: Vec<Option<usize>> = (0..6).map(|row| sync.follow(1, row)).collect();
        assert_eq!(
            rows,
            vec![Some(0), Some(3), Some(4), Some(1), Some(2), Some(5)]
        );
        // The gap before a row follows the row, and the end stays the end.
        let gaps: Vec<Option<usize>> = (0..=6).map(|gap| sync.follow_gap(1, gap)).collect();
        let mut expected = rows;
        expected.push(Some(6));
        assert_eq!(gaps, expected);
        sync.record(
            QueueEdit::Insert {
                at: 0,
                paths: vec![p("/x")],
            },
            7,
        );
        sync.record(QueueEdit::Remove(vec![4]), 6);
        // [x 0 3 4 2 5]: a drop before 5 in the first queue lands before
        // 5, and one before the removed 1 where it was.
        assert_eq!(sync.follow_gap(1, 5), Some(5));
        assert_eq!(sync.follow_gap(1, 1), Some(4));
        assert!(matches!(
            sync.resolve(
                1,
                BridgeQueueCommand::MoveRows {
                    rows: vec![1, 2, 0],
                    to: RowsMove::Before(5),
                },
            ),
            // Row 1 was removed; 2 and 0 are rows 4 and 1 now.
            Ok(Some(BridgeQueueCommand::MoveRows { rows, to: RowsMove::Before(5) }))
                if rows == vec![4, 1]
        ));
        // Every row of the move is gone: nothing is left to move.
        assert!(matches!(
            sync.resolve(
                3,
                BridgeQueueCommand::MoveRows {
                    rows: vec![4],
                    to: RowsMove::Up,
                },
            ),
            Ok(None)
        ));
        sync.reset();
        assert!(sync.follow_gap(2, 0).is_none());
    }

    #[test]
    fn a_row_range_move_applies_to_paths_only_when_it_fits() {
        let mut paths = vec![p("/0"), p("/1"), p("/2"), p("/3")];
        let edit = QueueEdit::MoveRows {
            from: 0,
            count: 2,
            to: 2,
        };
        assert!(edit.apply_to(&mut paths));
        assert_eq!(paths, vec![p("/2"), p("/3"), p("/0"), p("/1")]);
        let too_far = QueueEdit::MoveRows {
            from: 3,
            count: 2,
            to: 0,
        };
        assert!(!too_far.apply_to(&mut paths));
        assert_eq!(paths.len(), 4);
    }

    /// Where row `row` of an engine report made once the engine had
    /// applied `applied` edits is now.
    fn engine_row(sync: &mut QueueSync, applied: u64, row: usize) -> Option<usize> {
        let revision = sync.engine_revision(applied);
        sync.follow(revision, row)
    }

    #[test]
    fn an_engine_report_is_at_the_revision_of_the_last_edit_it_applied() {
        let mut sync = sent();
        let start = sync.revision();
        sync.record(QueueEdit::Move { from: 0, to: 2 }, 3);
        sync.sent_to_engine(1);
        let moved = sync.revision();
        // A mark leaves the rows at the revision of the edit before it.
        sync.sent_to_engine(2);
        sync.record(QueueEdit::Remove(vec![0]), 2);
        sync.sent_to_engine(3);
        assert_eq!(sync.engine_revision(0), start);
        // Row 0 went to row 2, and is row 1 once row 0 is removed.
        assert_eq!(engine_row(&mut sync, 0, 0), Some(1));
        assert_eq!(sync.engine_revision(1), moved);
        assert_eq!(sync.engine_revision(2), moved);
        assert_eq!(sync.engine_revision(3), sync.revision());
        // A rename keeps the rows; the engine's report stays followable.
        sync.record(QueueEdit::SetPaths(vec![(0, p("/renamed"))]), 2);
        assert_eq!(engine_row(&mut sync, 3, 1), Some(1));
    }

    #[test]
    fn an_engine_report_from_before_a_replacement_or_the_journal_has_no_rows_now() {
        let mut sync = sent();
        sync.sent_to_engine(1);
        sync.reset();
        sync.sent_to_engine(2);
        assert_eq!(engine_row(&mut sync, 1, 0), None);
        assert_eq!(engine_row(&mut sync, 2, 0), Some(0));

        let mut sync = sent();
        for sent in 1..=(MAX_JOURNAL_EDITS as u64 + 1) {
            sync.record(QueueEdit::Move { from: 0, to: 1 }, 2);
            sync.sent_to_engine(sent);
        }
        assert!(sync.engine_edits.len() <= MAX_JOURNAL_EDITS);
        assert_eq!(engine_row(&mut sync, 0, 0), None);
        let last = MAX_JOURNAL_EDITS as u64 + 1;
        assert_eq!(engine_row(&mut sync, last - 1, 0), Some(1));
        assert_eq!(engine_row(&mut sync, last, 0), Some(0));
    }
}
