// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import "../logic/KeyUtils.js" as KeyUtils
import "../logic/ListRows.js" as ListRows

QtObject {
    id: root

    required property var uiBridge
    required property var tagEditorApi
    required property var openTagEditorDialog
    // Opens Properties for a request of the PropertiesController's.
    property var openProperties: function(request) {}

    property var playAt: function(index) { root.uiBridge.playAt(index) }
    // Opens Find in Queue, which J opens while the queue has the focus.
    property var openFindInQueue: function() {}
    property var view: null
    property var selectedIndices: []
    property var selectedIndexLookup: ({})
    // The row the keyboard is on while no row is highlighted, which the
    // queue rings and the keys move on from: the queue picks one as it
    // gains focus (see ensureCurrentRow). It follows its row through edits.
    property int focusRowIndex: -1
    // The row the keyboard is on: the queue rings it while it has focus.
    readonly property int currentRowIndex: {
        const primary = root.primarySelectedIndex()
        if (primary >= 0) {
            return primary
        }
        return root.focusRowIndex < root.uiBridge.queueLength ? root.focusRowIndex : -1
    }
    property int selectionAnchorIndex: -1
    property int lastSyncedBridgeSelectedIndex: -2
    property bool _rowsChangedSinceSync: false
    property int lastCenteredIndex: -2
    property string lastAutoCenterPlaybackState: ""
    property string lastAutoCenterTrackPath: ""
    property bool autoCenterSelection: true
    // Whether the latest reorder the user made was a drag, whose displaced
    // rows slide into place; reorders by the keyboard or the menu are
    // instant, so repeated moves never lag (#373 Motion).
    property bool movesSlide: false
    property int _pendingScrollIndex: -1
    property var _pendingScrollView: null

    // The backend changes the rows one edit at a time, so the selection
    // follows its rows through edits elsewhere in the queue. A whole new
    // queue starts from the backend's selection.
    property Connections _queueRowsConnections: Connections {
        target: root.uiBridge && root.uiBridge.queueRows
            && typeof root.uiBridge.queueRows.rowCount === "function"
            ? root.uiBridge.queueRows
            : null

        function onRowsInserted(parent, first, last) {
            const count = last - first + 1
            root._remapSelection(function(index) {
                return index >= first ? index + count : index
            })
            root._rowsChangedSinceSync = true
        }

        function onRowsRemoved(parent, first, last) {
            const count = last - first + 1
            const hadSelection = root.selectedIndices.length > 0
            root._remapSelection(function(index) {
                if (index < first) {
                    return index
                }
                return index > last ? index - count : -1
            })
            // When the last highlighted row goes, the row that moves into
            // its place is highlighted, as the backend selects it.
            if (hadSelection && root.selectedIndices.length === 0
                    && root.uiBridge.queueLength > 0) {
                const next = Math.min(first, root.uiBridge.queueLength - 1)
                root.setSelectedIndices([next])
                root.selectionAnchorIndex = next
            }
            root._rowsChangedSinceSync = true
        }

        // Rows start..end moved before the row that was at `row`.
        function onRowsMoved(parent, start, end, destination, row) {
            const count = end - start + 1
            const newStart = row > end ? row - count : row
            root._remapSelection(function(index) {
                if (index >= start && index <= end) {
                    return newStart + index - start
                }
                if (row > end && index > end && index < row) {
                    return index - count
                }
                if (row < start && index >= row && index < start) {
                    return index + count
                }
                return index
            })
            root._rowsChangedSinceSync = true
        }

        function onModelReset() {
            root.focusRowIndex = -1
            root.resetSelectionForUpdatedQueue()
            root.lastSyncedBridgeSelectedIndex = root.uiBridge.selectedQueueIndex
        }
    }

    // An undo brought rows back; they are highlighted again, as they were
    // when they were removed.
    property Connections _queueUndoConnections: Connections {
        target: root.uiBridge
        ignoreUnknownSignals: true

        function onQueueUndoRestored(rows) {
            root.selectRestoredRows(rows)
        }
    }

    function selectRestoredRows(rows) {
        const indices = []
        for (let i = 0; i < rows.length; ++i) {
            const index = rows[i]
            if (index >= 0 && index < root.uiBridge.queueLength) {
                indices.push(index)
            }
        }
        if (indices.length === 0) {
            return
        }
        indices.sort(function(a, b) { return a - b })
        root.setSelectedIndices(indices)
        const selected = root.uiBridge.selectedQueueIndex
        const primary = root.isIndexSelected(selected) ? selected : indices[0]
        root.selectionAnchorIndex = primary
        if (primary !== selected) {
            root.uiBridge.selectQueueIndex(primary)
        }
        root.ensureIndexVisible(primary)
    }

    // Move each selected row, and the anchor, to where `map` says it is
    // now; -1 drops it.
    function _remapSelection(map) {
        const next = []
        for (let i = 0; i < root.selectedIndices.length; ++i) {
            const mapped = map(root.selectedIndices[i])
            if (mapped >= 0) {
                next.push(mapped)
            }
        }
        next.sort(function(a, b) { return a - b })
        root.setSelectedIndices(next)
        if (root.selectionAnchorIndex >= 0) {
            root.selectionAnchorIndex = map(root.selectionAnchorIndex)
        }
        if (root.focusRowIndex >= 0) {
            root.focusRowIndex = map(root.focusRowIndex)
        }
    }

    property Timer _scrollTimer: Timer {
        interval: 0
        onTriggered: {
            const view = root._pendingScrollView
            const idx = root._pendingScrollIndex
            root._pendingScrollIndex = -1
            root._pendingScrollView = null
            if (!view || idx < 0) return
            root._containIndex(view, idx)
        }
    }

    // The view's rows are `view.rowHeight` high, which it gets from the font.
    function _containIndex(view, index) {
        const rowTop = index * view.rowHeight
        const rowBottom = rowTop + view.rowHeight
        const viewTop = view.contentY
        const viewBottom = viewTop + view.height
        if (rowTop >= viewTop && rowBottom <= viewBottom) {
            return
        }
        const maxY = Math.max(0, view.contentHeight - view.height)
        let targetY
        if (rowTop < viewTop) {
            targetY = rowTop
        } else {
            targetY = rowBottom - view.height
        }
        view.contentY = Math.max(0, Math.min(maxY, targetY))
    }

    // As the queue gains the keyboard with no row highlighted, a row it
    // shows becomes the current one, so its ring shows where the keyboard
    // is: the playing row, otherwise the first row shown. The selection
    // stays as it is, and the view does not move: the row is one it shows.
    function ensureCurrentRow() {
        if (!root.view || root.primarySelectedIndex() >= 0) {
            return
        }
        const range = ListRows.shownRange(root.view)
        if (range.first < 0) {
            return
        }
        if (root.currentRowIndex >= range.first && root.currentRowIndex <= range.last) {
            return
        }
        const playing = root.uiBridge.playingQueueIndex
        root.focusRowIndex = playing >= range.first && playing <= range.last ? playing : range.first
    }

    function registerView(view) {
        root.view = view
    }

    function selectionCount() {
        return root.selectedIndices.length
    }

    function isIndexSelected(index) {
        return !!root.selectedIndexLookup[index]
    }

    // The highlighted row that single-row actions use: the backend's
    // selection when it is highlighted, otherwise the first highlighted
    // row after it, or the last one before it.
    function primarySelectedIndex() {
        const selected = root.uiBridge.selectedQueueIndex
        if (root.isIndexSelected(selected)) {
            return selected
        }
        let after = -1
        let before = -1
        for (let i = 0; i < root.selectedIndices.length; ++i) {
            const idx = root.selectedIndices[i]
            if (!root.isIndexSelected(idx)) {
                continue
            }
            if (idx >= selected) {
                if (after < 0 || idx < after) {
                    after = idx
                }
            } else if (idx > before) {
                before = idx
            }
        }
        return after >= 0 ? after : before
    }

    function setSelectedIndices(indices) {
        const next = indices || []
        root.selectedIndices = next
        const lookup = ({})
        for (let i = 0; i < next.length; ++i) {
            const idx = next[i]
            if (idx >= 0 && idx < root.uiBridge.queueLength) {
                lookup[idx] = true
            }
        }
        root.selectedIndexLookup = lookup
    }

    function resetSelectionForUpdatedQueue() {
        if (root.uiBridge.selectedQueueIndex >= 0
                && root.uiBridge.selectedQueueIndex < root.uiBridge.queueLength) {
            root.setSelectedIndices([root.uiBridge.selectedQueueIndex])
            root.selectionAnchorIndex = root.uiBridge.selectedQueueIndex
        } else {
            root.setSelectedIndices([])
            root.selectionAnchorIndex = -1
        }
    }

    function clearSelection() {
        // The row the keyboard was on stays the current one.
        const primary = root.primarySelectedIndex()
        if (primary >= 0) {
            root.focusRowIndex = primary
        }
        root.setSelectedIndices([])
        // Shift goes on from that row, as in Qt's item views.
        root.selectionAnchorIndex = primary
        root.uiBridge.selectQueueIndex(-1)
    }

    // A click below the last row clears the selection, as in Qt's item
    // views; with Ctrl or Shift it keeps it.
    function clickEmptySpace(modifiers) {
        if ((modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) === 0) {
            root.clearSelectedRows()
        }
    }

    // Clears the selection, if there is one; the row the keyboard is on
    // stays the current one. Returns whether there was one.
    function clearSelectedRows() {
        if (root.selectedIndices.length === 0) {
            return false
        }
        root.clearSelection()
        return true
    }

    function handleSnapshotChanged(view) {
        const playlistView = view || root.view
        if (!playlistView) {
            return
        }
        root.view = playlistView
        const playbackState = root.uiBridge.playbackState || ""
        const currentTrackPath = root.uiBridge.currentTrackPath || ""
        if (!root.autoCenterSelection) {
            root.lastAutoCenterPlaybackState = playbackState
            root.lastAutoCenterTrackPath = currentTrackPath
            return
        }
        const targetIndex = root.uiBridge.playingQueueIndex
        if (playbackState === "Stopped"
                && root.lastAutoCenterPlaybackState !== "Stopped") {
            root.lastAutoCenterPlaybackState = playbackState
            root.lastAutoCenterTrackPath = currentTrackPath
            return
        }
        const trackChanged = currentTrackPath.length > 0
            && currentTrackPath !== root.lastAutoCenterTrackPath
        const resumedFromStop = playbackState !== "Stopped"
            && root.lastAutoCenterPlaybackState === "Stopped"
        const needsInitialCenter = root.lastCenteredIndex < 0
        if (targetIndex >= 0 && (trackChanged || resumedFromStop || needsInitialCenter)) {
            if (playlistView.visible && playlistView.height > 0) {
                root._pendingScrollIndex = targetIndex
                root._pendingScrollView = playlistView
                root._scrollTimer.restart()
            }
            root.lastCenteredIndex = targetIndex
        }
        root.lastAutoCenterPlaybackState = playbackState
        root.lastAutoCenterTrackPath = currentTrackPath
    }

    function setSingleSelection(index) {
        if (index < 0 || index >= root.uiBridge.queueLength) {
            root.clearSelection()
            return
        }
        if (root.selectedIndices.length === 1
                && root.selectedIndices[0] === index
                && root.selectionAnchorIndex === index
                && root.uiBridge.selectedQueueIndex === index) {
            return
        }
        root.setSelectedIndices([index])
        root.selectionAnchorIndex = index
        root.uiBridge.selectQueueIndex(index)
    }

    function setRangeSelection(index) {
        if (index < 0 || index >= root.uiBridge.queueLength) {
            return
        }
        const anchor = root.selectionAnchorIndex >= 0
            ? root.selectionAnchorIndex
            : (root.uiBridge.selectedQueueIndex >= 0 ? root.uiBridge.selectedQueueIndex : index)
        const first = Math.min(anchor, index)
        const last = Math.max(anchor, index)
        const indices = []
        for (let i = first; i <= last; ++i) {
            indices.push(i)
        }
        root.setSelectedIndices(indices)
        root.selectionAnchorIndex = anchor
        root.uiBridge.selectQueueIndex(index)
    }

    function toggleSelection(index) {
        if (index < 0 || index >= root.uiBridge.queueLength) {
            return
        }
        const indices = root.selectedIndices.slice()
        const pos = indices.indexOf(index)
        if (pos >= 0) {
            indices.splice(pos, 1)
        } else {
            indices.push(index)
            indices.sort(function(a, b) { return a - b })
        }
        if (indices.length === 0) {
            root.focusRowIndex = index
        }
        root.setSelectedIndices(indices)
        root.selectionAnchorIndex = index
        if (indices.length > 0) {
            root.uiBridge.selectQueueIndex(index)
        } else {
            root.uiBridge.selectQueueIndex(-1)
        }
    }

    // A press on one of several highlighted rows may start a drag of all
    // of them, so the highlight stays until the press turns out to be a
    // click, as in file managers.
    property int _clickCollapseIndex: -1

    function pressRow(index, button, modifiers) {
        const plain = (modifiers & (Qt.ShiftModifier | Qt.ControlModifier)) === 0
        if (button === Qt.LeftButton && plain
                && root.isIndexSelected(index) && root.selectedIndices.length > 1) {
            root._clickCollapseIndex = index
            root.selectionAnchorIndex = index
            root.uiBridge.selectQueueIndex(index)
            return
        }
        root._clickCollapseIndex = -1
        root.handleRowSelection(index, button, modifiers)
    }

    // The press on row `index` ended: a click that was not a drag selects
    // the row alone.
    function releaseRow(index, dragged) {
        const collapse = root._clickCollapseIndex
        root._clickCollapseIndex = -1
        if (!dragged && collapse >= 0 && collapse === index) {
            root.setSingleSelection(index)
        }
    }

    function cancelRowPress() {
        root._clickCollapseIndex = -1
    }

    function handleRowSelection(index, button, modifiers) {
        const shift = (modifiers & Qt.ShiftModifier) !== 0
        const ctrl = (modifiers & Qt.ControlModifier) !== 0
        if (shift) {
            root.setRangeSelection(index)
            return
        }
        if (ctrl) {
            root.toggleSelection(index)
            return
        }
        if (button === Qt.RightButton && root.isIndexSelected(index)) {
            root.selectionAnchorIndex = index
            root.uiBridge.selectQueueIndex(index)
            return
        }
        root.setSingleSelection(index)
    }

    function syncSelectionToCurrentQueue() {
        const valid = []
        const seen = ({})
        for (let i = 0; i < root.selectedIndices.length; ++i) {
            const idx = root.selectedIndices[i]
            if (idx >= 0 && idx < root.uiBridge.queueLength && !seen[idx]) {
                seen[idx] = true
                valid.push(idx)
            }
        }
        valid.sort(function(a, b) { return a - b })
        if (valid.length === 0 && root.uiBridge.selectedQueueIndex >= 0) {
            valid.push(root.uiBridge.selectedQueueIndex)
        }
        root.setSelectedIndices(valid)
        if (root.selectionAnchorIndex < 0 || root.selectionAnchorIndex >= root.uiBridge.queueLength) {
            root.selectionAnchorIndex = valid.length > 0 ? valid[valid.length - 1] : -1
        }
    }

    function selectRelative(delta) {
        if (root.uiBridge.queueLength <= 0) {
            return
        }
        const current = root.currentRowIndex >= 0
            ? root.currentRowIndex
            : (root.uiBridge.selectedQueueIndex >= 0
                ? root.uiBridge.selectedQueueIndex
                : root.uiBridge.playingQueueIndex)
        const base = current >= 0 ? current : 0
        const nextIdx = Math.max(0, Math.min(root.uiBridge.queueLength - 1, base + delta))
        root.setSingleSelection(nextIdx)
    }

    // Move every highlighted row one row up (`delta` < 0) or down; each run
    // of rows moves as a whole and stops at the end of the queue.
    function moveSelected(delta) {
        if (root.selectedIndices.length === 0 || delta === 0) {
            return
        }
        root.movesSlide = false
        root.uiBridge.shiftQueueRows(root.selectedIndices.slice(), delta)
    }

    // The rows an action on row `index` moves: the highlighted rows when it
    // is one of them, otherwise the row.
    function rowsFor(index) {
        if (root.isIndexSelected(index) && root.selectedIndices.length > 1) {
            return root.selectedIndices.slice()
        }
        return [index]
    }

    // Mark the rows the menu of row `index` acts on to play next, or unmark
    // them when every one is marked.
    function togglePlayNextOf(index) {
        if (index < 0 || index >= root.uiBridge.queueLength) {
            return
        }
        root.uiBridge.togglePlayNext(root.rowsFor(index))
    }

    // Whether every row the menu of row `index` acts on is marked to play
    // next, so that its item unmarks them.
    function allPlayNextOf(index) {
        return index >= 0 && root.uiBridge.allPlayNext(root.rowsFor(index))
    }

    // Q alone, the queue's key for Play Next, as Enter plays and Delete
    // removes. Shortcuts the user gave it elsewhere wait while the queue
    // has the focus.
    function isPlayNextKey(event) {
        return event.key === Qt.Key_Q && KeyUtils.isUnmodified(event)
    }

    // J alone, which opens Find in Queue from the queue, as Winamp's Jump
    // to File; the queue has no type-ahead to take it. Shortcuts the user
    // gave it elsewhere wait while the queue has the focus.
    function isFindInQueueKey(event) {
        return event.key === Qt.Key_J && KeyUtils.isUnmodified(event)
    }

    // Mark the selected rows to play next, or, with none selected, the
    // ringed row; or unmark them when every one is marked.
    function togglePlayNextOfSelection() {
        const rows = root.selectedIndices.length > 0
            ? root.selectedIndices.slice()
            : (root.currentRowIndex >= 0 ? [root.currentRowIndex] : [])
        if (rows.length > 0) {
            root.uiBridge.togglePlayNext(rows)
        }
    }

    // Whether moveRowsOf(index, delta) moves any row: a run of its rows
    // moves while an unmoved row is beside it that way, so nothing moves
    // only when the rows fill the start (up) or the end (down) of the queue.
    function canMoveRowsOf(index, delta) {
        const length = root.uiBridge.queueLength
        if (index < 0 || index >= length || delta === 0) {
            return false
        }
        const rows = root.rowsFor(index)
            .filter(function(row, i, all) { return row >= 0 && row < length && all.indexOf(row) === i })
            .sort(function(a, b) { return a - b })
        return delta < 0
            ? rows[rows.length - 1] > rows.length - 1
            : rows[0] < length - rows.length
    }

    function moveRowsOf(index, delta) {
        if (index < 0 || index >= root.uiBridge.queueLength || delta === 0) {
            return
        }
        root.movesSlide = false
        root.uiBridge.shiftQueueRows(root.rowsFor(index), delta)
    }

    // Drops before row `insertIndex`, the queue length for after the last
    // row: queue rows dragged from row `from` move there, as one change to
    // undo; library rows and files are inserted there.
    function dropQueueRows(from, insertIndex) {
        if (from < 0 || from >= root.uiBridge.queueLength || insertIndex < 0) {
            return
        }
        root.movesSlide = true
        root.uiBridge.moveQueueRows(root.rowsFor(from), insertIndex)
    }

    function dropLibraryRow(libraryController, rowMap, insertIndex) {
        libraryController.insertRowItems(rowMap, insertIndex)
    }

    function dropExternalPaths(paths, insertIndex) {
        if (paths.length > 0) {
            root.uiBridge.insertPaths(paths, insertIndex)
        }
    }

    // Where rows dropped `y` below the first row's top go: before the row
    // whose upper half it is in, after the last row past it.
    function dropInsertIndex(y, rowHeight) {
        if (rowHeight <= 0) {
            return root.uiBridge.queueLength
        }
        const index = Math.floor((y + rowHeight * 0.5) / rowHeight)
        return Math.max(0, Math.min(root.uiBridge.queueLength, index))
    }

    function openTagEditorForRow(rowIndex) {
        if (rowIndex < 0) {
            return
        }
        let indices = [rowIndex]
        if (root.isIndexSelected(rowIndex) && root.selectedIndices.length > 1) {
            indices = root.selectedIndices.slice().sort(function(a, b) { return a - b })
        }
        const selections = []
        for (let i = 0; i < indices.length; ++i) {
            const path = root.uiBridge.queuePathAt(indices[i])
            if (path && path.length > 0) {
                selections.push({ path: path })
            }
        }
        if (selections.length > 0 && root.tagEditorApi.openSelection(selections)) {
            root.openTagEditorDialog()
        }
    }

    // Properties of the row's track, or of every selected track when the
    // row is one of several selected.
    function showPropertiesForRow(rowIndex) {
        if (rowIndex < 0) {
            return
        }
        let indices = [rowIndex]
        if (root.isIndexSelected(rowIndex) && root.selectedIndices.length > 1) {
            indices = root.selectedIndices.slice().sort(function(a, b) { return a - b })
        }
        const items = []
        for (let i = 0; i < indices.length; ++i) {
            const path = root.uiBridge.queuePathAt(indices[i])
            if (path && path.length > 0) {
                items.push({ kind: "track", path: path })
            }
        }
        if (items.length > 0) {
            root.openProperties({
                subject: items.length === 1 ? "track" : "selection",
                title: "",
                items: items
            })
        }
    }

    function firstSelectedIndex() {
        let first = -1
        for (let i = 0; i < root.selectedIndices.length; ++i) {
            const idx = root.selectedIndices[i]
            if (idx < 0 || idx >= root.uiBridge.queueLength) {
                continue
            }
            if (first < 0 || idx < first) {
                first = idx
            }
        }
        return first
    }

    function playFirstSelectedTrack() {
        const target = root.firstSelectedIndex()
        if (target >= 0) {
            root.playAt(target)
        }
    }

    function pageStep() {
        if (!root.view || root.view.rowHeight <= 0) {
            return 1
        }
        return Math.max(1, Math.floor(root.view.height / root.view.rowHeight) - 1)
    }

    function ensureIndexVisible(index) {
        if (!root.view || index < 0) {
            return
        }
        root._containIndex(root.view, index)
    }

    function selectAllItems() {
        if (root.uiBridge.queueLength <= 0) {
            root.clearSelection()
            return
        }
        const indices = []
        for (let i = 0; i < root.uiBridge.queueLength; ++i) {
            indices.push(i)
        }
        const primary = root.uiBridge.selectedQueueIndex >= 0
            ? root.uiBridge.selectedQueueIndex
            : 0
        root.setSelectedIndices(indices)
        root.selectionAnchorIndex = primary
        root.uiBridge.selectQueueIndex(primary)
    }

    function handlePlaylistKeyPress(event) {
        if (!event) {
            return
        }
        const modifiers = event.modifiers || Qt.NoModifier
        const ctrl = (modifiers & Qt.ControlModifier) !== 0
        const shift = (modifiers & Qt.ShiftModifier) !== 0

        // Escape clears the selection; a row drag, which the view stops
        // first, takes it before.
        if (event.key === Qt.Key_Escape && KeyUtils.isUnmodified(event)) {
            event.accepted = root.clearSelectedRows()
            return
        }

        if (!ctrl && !shift
                && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
            // With no row highlighted, the ringed row plays.
            if (root.selectedIndices.length === 0 && root.currentRowIndex >= 0) {
                root.playAt(root.currentRowIndex)
            } else {
                root.playFirstSelectedTrack()
            }
            event.accepted = true
            return
        }

        if (ctrl && !shift && event.key === Qt.Key_A) {
            root.selectAllItems()
            event.accepted = true
            return
        }

        if (root.isPlayNextKey(event)) {
            root.togglePlayNextOfSelection()
            event.accepted = true
            return
        }

        if (root.isFindInQueueKey(event)) {
            root.openFindInQueue()
            event.accepted = true
            return
        }

        // Delete reaches the queue only while the queue view has focus, so
        // it never removes tracks the user is not looking at.
        if (!ctrl && !shift && event.key === Qt.Key_Delete) {
            root.removeSelectedTrack()
            event.accepted = true
            return
        }

        let delta = 0
        if (event.key === Qt.Key_Up) {
            delta = -1
        } else if (event.key === Qt.Key_Down) {
            delta = 1
        } else if (event.key === Qt.Key_PageUp) {
            delta = -root.pageStep()
        } else if (event.key === Qt.Key_PageDown) {
            delta = root.pageStep()
        } else if (event.key === Qt.Key_Home) {
            delta = -root.uiBridge.queueLength
        } else if (event.key === Qt.Key_End) {
            delta = root.uiBridge.queueLength
        } else {
            return
        }

        if (root.uiBridge.queueLength <= 0) {
            event.accepted = true
            return
        }

        const current = root.currentRowIndex >= 0
            ? root.currentRowIndex
            : (root.uiBridge.selectedQueueIndex >= 0
                ? root.uiBridge.selectedQueueIndex
                : (root.uiBridge.playingQueueIndex >= 0 ? root.uiBridge.playingQueueIndex : 0))
        const next = Math.max(0, Math.min(root.uiBridge.queueLength - 1, current + delta))
        if (shift) {
            root.setRangeSelection(next)
        } else {
            root.setSingleSelection(next)
        }
        root.ensureIndexVisible(next)
        event.accepted = true
    }

    // Removes the highlighted rows. They stay highlighted until the
    // backend's removal arrives, which then selects the row that moves into
    // their place.
    function removeSelectedTrack() {
        if (root.selectedIndices.length === 0) {
            return
        }
        const indices = root.selectedIndices.slice()
        indices.sort(function(a, b) { return b - a })
        if (root.uiBridge.queueLength > 0 && indices.length >= root.uiBridge.queueLength) {
            root.uiBridge.clearQueue()
            root.setSelectedIndices([])
            root.selectionAnchorIndex = -1
            return
        }
        root.uiBridge.removeIndices(indices)
    }

    function handleBridgeSnapshotUpdate() {
        if (root.uiBridge.selectedQueueIndex !== root.lastSyncedBridgeSelectedIndex) {
            root.syncSelectionToCurrentQueue()
        }
        // An edit can remove the backend's selected row while other
        // highlighted rows survive; the backend then selects a row that is
        // not highlighted. The rows have their new revision by now, so the
        // selection command names the row the user sees.
        if (root._rowsChangedSinceSync) {
            root._rowsChangedSinceSync = false
            const primary = root.primarySelectedIndex()
            if (primary >= 0 && primary !== root.uiBridge.selectedQueueIndex) {
                root.uiBridge.selectQueueIndex(primary)
            }
            if (primary >= 0 && root.selectionAnchorIndex < 0) {
                root.selectionAnchorIndex = primary
            }
        }
        root.lastSyncedBridgeSelectedIndex = root.uiBridge.selectedQueueIndex
    }

    function initializeFromBridge() {
        root.lastAutoCenterPlaybackState = root.uiBridge.playbackState
        root.lastAutoCenterTrackPath = root.uiBridge.currentTrackPath
        root.syncSelectionToCurrentQueue()
        root.lastSyncedBridgeSelectedIndex = root.uiBridge.selectedQueueIndex
    }
}
