// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15

QtObject {
    id: root

    required property var uiBridge
    required property var globalSearchModelApi
    required property var requestLibraryRevealForSearchRow
    required property var focusLibraryViewForNavigation
    required property var requestOpenInFileBrowserForSearchRow
    // Opens Properties for a request of the PropertiesController's.
    property var openProperties: function(request) {}

    property int selectedDisplayIndex: -1
    property bool opening: false
    property bool ignoreRefocusFind: false
    property var dialog: null
    property var queryField: null
    property var resultsView: null
    property string pendingPrefillText: ""
    property string openInitialText: ""
    // The searches whose results were used this session, newest first,
    // shown before typing. Kept in memory only.
    property var recentQueries: []
    readonly property int maxRecentQueries: 5
    // A section being expanded: its type and how many of its results
    // showed, so that the selection moves to the first one revealed.
    property var pendingExpansion: null
    // What a key pressed while the rows were not yet the results of the
    // query as typed does once they are: "activate", "queue", "playNext"
    // or "reveal"
    // (#723). Editing the query, another key or closing drops it.
    property string pendingAction: ""
    // Whether the rows are the results of the query as typed: not an older
    // query's, kept while a newer one runs or after the field was cleared.
    // An expansion searches the same query for more of its results.
    readonly property bool rowsMatchQuery: !root.uiBridge.globalSearchModelRetained
        && (!root.uiBridge.globalSearchBusy || root.pendingExpansion !== null)
    onRowsMatchQueryChanged: if (root.rowsMatchQuery) root.takePendingAction()
    readonly property bool dialogVisible: !!root.dialog && root.dialog.visible
    readonly property bool dialogHasActiveInputFocus: root.dialogVisible
        && ((root.queryField && root.queryField.activeFocus)
            || (root.resultsView && root.resultsView.activeFocus))

    property Timer openSettleTimer: Timer {
        interval: 260
        repeat: false
        onTriggered: root.ignoreRefocusFind = false
    }

    function registerRefs(dialog, queryField, resultsView) {
        root.dialog = dialog
        root.queryField = queryField
        root.resultsView = resultsView
    }

    function rowCount() {
        return root.resultsView ? (root.resultsView.count || 0) : 0
    }

    function syncSelectionAfterResultsChange() {
        const firstIndex = root.nextSelectableIndex(-1, 1, false)
        if (root.selectedDisplayIndex < 0 || !root.isSearchRowSelectable(root.selectedDisplayIndex)) {
            root.selectedDisplayIndex = firstIndex
        } else if (root.selectedDisplayIndex >= root.rowCount()) {
            root.selectedDisplayIndex = firstIndex
        }
    }

    function selectFirstItem() {
        const firstIndex = root.nextSelectableIndex(-1, 1, false)
        root.selectedDisplayIndex = firstIndex
    }

    function searchFirstSelectableIndex() {
        return root.nextSelectableIndex(-1, 1, false)
    }

    function searchLastSelectableIndex() {
        return root.nextSelectableIndex(root.rowCount(), -1, false)
    }

    function isSearchRowSelectable(index) {
        return root.globalSearchModelApi ? !!root.globalSearchModelApi.isSelectableIndex(index) : false
    }

    function nextSelectableIndex(startIndex, step, wrap) {
        if (!root.globalSearchModelApi) {
            return -1
        }
        return root.globalSearchModelApi.nextSelectableIndex(startIndex, step, wrap)
    }

    function moveSelectionByPage(direction) {
        if (root.rowCount() === 0) {
            return false
        }
        const stepDir = direction < 0 ? -1 : 1
        const pageRows = Math.max(
            1,
            Math.floor((root.resultsView ? root.resultsView.height : 240)
                / (root.resultsView ? root.resultsView.resultRowHeight : 32)) - 1)
        let index = root.selectedDisplayIndex
        if (!root.isSearchRowSelectable(index)) {
            index = stepDir > 0 ? root.searchFirstSelectableIndex() : root.searchLastSelectableIndex()
        }
        if (index < 0) {
            return false
        }
        let moved = false
        for (let i = 0; i < pageRows; ++i) {
            const next = root.nextSelectableIndex(index, stepDir, false)
            if (next < 0) {
                break
            }
            index = next
            moved = true
        }
        if (!moved) {
            return false
        }
        return root.selectDisplayIndex(index)
    }

    function selectDisplayIndex(index) {
        if (!root.isSearchRowSelectable(index)) {
            return false
        }
        root.selectedDisplayIndex = index
        if (root.resultsView && index >= 0 && index < root.rowCount()) {
            root.resultsView.cancelFlick()
            root.ensureSelectionVisible(index)
            // Recycled delegates can finish changing height during layout.
            // Only correct the same selection; a newer key press wins.
            Qt.callLater(function() {
                if (root.dialogVisible && root.selectedDisplayIndex === index
                        && root.resultsView && !root.resultsView.moving)
                    root.ensureSelectionVisible(index)
            })
        }
        return true
    }

    function ensureSelectionVisible(index) {
        root.resultsView.forceLayout()
        if (index === root.searchFirstSelectableIndex()) {
            // Variable-height, recycled delegates can move the list origin.
            root.resultsView.positionViewAtBeginning()
        } else {
            root.resultsView.positionViewAtIndex(index, ListView.Contain)
        }
    }

    function selectedRow() {
        if (!root.isSearchRowSelectable(root.selectedDisplayIndex)) {
            return null
        }
        const row = root.globalSearchModelApi
            ? root.globalSearchModelApi.rowDataAt(root.selectedDisplayIndex)
            : null
        return row || null
    }

    function openDialog() {
        // A palette that is fading out opens again.
        if (root.dialogVisible && !root.dialog.closing) {
            root.focusQueryField(!root.ignoreRefocusFind)
            return
        }
        root.beginOpen()
        if (root.dialog) {
            root.dialog.open()
        }
    }

    function focusQueryField(selectAll) {
        if (!root.queryField) {
            return
        }
        root.queryField.forceActiveFocus()
        if (selectAll) {
            root.queryField.selectAll()
        } else {
            root.queryField.cursorPosition = (root.queryField.text || "").length
        }
    }

    function beginOpen() {
        root.opening = true
        root.pendingAction = ""
        root.pendingExpansion = null
        root.ignoreRefocusFind = true
        root.pendingPrefillText = ""
        root.openInitialText = root.queryField ? (root.queryField.text || "") : ""
        // Closing cleared the search, so the text kept in the field is
        // searched again before the palette shows: until its results
        // arrive the search is in progress, not one that found nothing.
        root.uiBridge.setGlobalSearchQuery(root.openInitialText)
    }

    function handleDialogOpened() {
        root.opening = false
        root.ignoreRefocusFind = true
        openSettleTimer.restart()
        root.syncSelectionAfterResultsChange()
        root.focusQueryField(false)
        root.applyOpenText()
    }

    function endOpen(closeDialog) {
        root.opening = false
        root.ignoreRefocusFind = false
        openSettleTimer.stop()
        root.pendingAction = ""
        root.pendingPrefillText = ""
        root.openInitialText = ""
        if (closeDialog) {
            root.uiBridge.setGlobalSearchQuery("")
        }
    }

    function isPrintableChar(text) {
        return text.length === 1
            && text !== "\n"
            && text !== "\r"
            && text !== "\t"
    }

    function trimInitialSearchPrefix(currentText, initialText) {
        const current = currentText || ""
        const initial = initialText || ""
        if (initial.length > 0 && current !== initial && current.startsWith(initial)) {
            return current.slice(initial.length)
        }
        return current
    }

    function applyOpenText() {
        if (!root.queryField) {
            return
        }
        if ((root.pendingPrefillText || "").length > 0) {
            root.queryField.text = root.pendingPrefillText
            root.pendingPrefillText = ""
            return
        }

        const current = root.queryField.text || ""
        const initial = root.openInitialText || ""
        if (current.length <= 0) {
            return
        }
        const trimmed = root.trimInitialSearchPrefix(current, initial)
        if (trimmed !== current) {
            root.queryField.text = trimmed
            root.queryField.cursorPosition = (root.queryField.text || "").length
            return
        }
        if (current === initial) {
            root.queryField.selectAll()
        }
    }

    function tryCapturePrefill(event) {
        const shouldCapture = root.opening
            || (root.dialogVisible
                && root.ignoreRefocusFind
                && (!root.queryField || !root.queryField.activeFocus))
        if (!shouldCapture) {
            return false
        }
        if ((event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) !== 0) {
            return false
        }
        const openingText = event.text || ""
        if (!root.isPrintableChar(openingText)) {
            return false
        }
        if (root.dialogVisible && !root.opening && root.queryField) {
            const hasSelection = (root.queryField.selectedText || "").length > 0
            const current = root.queryField.text || ""
            if (hasSelection) {
                root.queryField.text = openingText
            } else {
                const alreadyTyped = root.trimInitialSearchPrefix(current, root.openInitialText || "")
                root.queryField.text = alreadyTyped + openingText
            }
            root.queryField.cursorPosition = (root.queryField.text || "").length
            root.focusQueryField(false)
        } else {
            root.pendingPrefillText += openingText
        }
        event.accepted = true
        return true
    }

    // Puts `query` first in the recent searches.
    function rememberQuery(query) {
        const text = String(query || "").trim()
        if (text.length === 0) {
            return
        }
        const folded = text.toLowerCase()
        const kept = root.recentQueries.filter(function(value) { return value.toLowerCase() !== folded })
        root.recentQueries = [text].concat(kept).slice(0, root.maxRecentQueries)
    }

    function rememberCurrentQuery() {
        root.rememberQuery(root.queryField ? root.queryField.text : "")
    }

    // Shows every result of a "more" row's section: at once the ones the
    // search has, as a section with another after it shows its first few
    // (#1041), and the rest when the bridge has fetched them.
    function expandRow(row) {
        if (!row || row.kind !== "more" || !root.globalSearchModelApi || root.uiBridge.globalSearchBusy) {
            return
        }
        const rowType = row.rowType || ""
        const fetch = root.globalSearchModelApi.hasMoreToFetch(rowType)
        if (fetch && !root.uiBridge.globalSearchCanExpand) {
            return
        }
        root.pendingExpansion = { rowType: rowType, shown: row.shownCount || 0 }
        root.globalSearchModelApi.showAllOf(rowType)
        if (fetch) {
            root.uiBridge.expandGlobalSearch(rowType)
        }
    }

    // After new rows: the first result an expansion revealed, or the first
    // result.
    function selectAfterRowsChanged() {
        const expansion = root.pendingExpansion
        root.pendingExpansion = null
        if (expansion && root.globalSearchModelApi && root.globalSearchModelApi.indexOfResult) {
            let index = root.globalSearchModelApi.indexOfResult(expansion.rowType, expansion.shown)
            if (index < 0) {
                index = root.globalSearchModelApi.indexOfResult(expansion.rowType, 0)
            }
            if (index >= 0 && root.selectDisplayIndex(index)) {
                return true
            }
        }
        root.selectFirstItem()
        return false
    }

    // After the rows were searched again for a library change: the
    // selection stays on its result, or where that is gone, on the row now
    // in its place (#1045). Nothing scrolls, and the focus stays.
    function keepSelectionAfterRefresh() {
        if (!root.globalSearchModelApi) {
            return
        }
        const index = root.globalSearchModelApi.indexAfterRefresh(root.selectedDisplayIndex)
        root.selectedDisplayIndex = index >= 0 ? index : root.searchFirstSelectableIndex()
    }

    // Holds `action` for the results of the query as typed when the rows
    // are not yet them; true when it was held.
    function deferUntilRowsMatchQuery(action) {
        root.pendingAction = root.rowsMatchQuery ? "" : action
        return root.pendingAction !== ""
    }

    // Takes the held action on the selection, now that the rows are the
    // results it was pressed for: on none when they found nothing, but
    // Enter searches their suggested spelling, as it does on the
    // suggestion held while they were searched (#1039).
    function takePendingAction() {
        const action = root.pendingAction
        root.pendingAction = ""
        if (!root.dialogVisible) return
        const suggestion = root.uiBridge.globalSearchSuggestion || ""
        if (action === "activate" && !root.selectedRow() && suggestion.length > 0) root.searchInstead(suggestion)
        else if (action === "activate") root.activateSelection()
        else if (action === "queue") root.queueSelection()
        else if (action === "playNext") root.playNextSelection()
        else if (action === "reveal") root.navigateSelectionToLibrary()
    }

    function navigateSelectionToLibrary() {
        if (root.deferUntilRowsMatchQuery("reveal")) return
        let row = root.selectedRow()
        if (!row) {
            const first = root.searchFirstSelectableIndex()
            if (first >= 0) {
                root.selectDisplayIndex(first)
                row = root.selectedRow()
            }
        }
        if (!row || row.kind !== "item") {
            return
        }
        root.rememberCurrentQuery()
        root.requestLibraryRevealForSearchRow(row)
        if (root.dialog) {
            root.dialog.close()
        }
        Qt.callLater(root.focusLibraryViewForNavigation)
    }

    function activateRow(row) {
        if (!root.rowsMatchQuery) return
        if (row && row.kind === "more") {
            root.expandRow(row)
            return
        }
        if (!row || row.kind !== "item") {
            return
        }
        root.rememberCurrentQuery()
        const rowType = row.rowType || ""
        if (rowType === "track") {
            root.uiBridge.replaceWithPaths([row.trackPath || ""])
        } else if (rowType === "album") {
            const albumName = (row.album || row.label || "").trim()
            root.uiBridge.replaceAlbumByKey(
                (row.artistKey || row.artist || "").trim(),
                (row.albumKey || albumName).trim())
        } else if (rowType === "artist") {
            root.uiBridge.replaceArtistByName((row.artistKey || row.artist || row.label || "").trim())
        }
        root.requestLibraryRevealForSearchRow(row)
        if (root.dialog) {
            root.dialog.close()
        }
    }

    function queueRow(row) {
        root.addRow(row, false)
    }

    // Adds the row to the end of the queue marked to play next, after the
    // rows marked already, as one change to undo.
    function playNextRow(row) {
        root.addRow(row, true)
    }

    // Adds the row to the end of the queue, marked to play next when
    // `playNext` says so.
    function addRow(row, playNext) {
        if (!root.rowsMatchQuery) return
        if (!row || row.kind !== "item") {
            return
        }
        root.rememberCurrentQuery()
        const rowType = row.rowType || ""
        if (rowType === "track") {
            if (playNext) root.uiBridge.playNextTrack(row.trackPath || "")
            else root.uiBridge.appendTrack(row.trackPath || "")
            return
        }
        if (rowType === "album") {
            const albumName = (row.album || row.label || "").trim()
            const artist = (row.artistKey || row.artist || "").trim()
            const album = (row.albumKey || albumName).trim()
            if (playNext) root.uiBridge.playNextAlbumByKey(artist, album)
            else root.uiBridge.appendAlbumByKey(artist, album)
            return
        }
        if (rowType === "artist") {
            const artist = (row.artistKey || row.artist || row.label || "").trim()
            if (playNext) root.uiBridge.playNextArtistByName(artist)
            else root.uiBridge.appendArtistByName(artist)
        }
    }

    function openRowInFileBrowser(row) {
        root.requestOpenInFileBrowserForSearchRow(row)
    }

    // Properties of a result: a track's file, or an album's or an artist's
    // tracks, by the library tree's keys, which the results share.
    function showPropertiesForRow(row) {
        if (!row || row.kind !== "item") {
            return
        }
        const rowType = row.rowType || "track"
        let item = null
        if (rowType === "artist" && (row.artistKey || "").length > 0) {
            item = { kind: "row", key: row.artistKey }
        } else if (rowType === "album" && (row.albumKey || "").length > 0) {
            item = { kind: "row", key: row.albumKey }
        } else if (rowType === "track" && (row.trackPath || "").length > 0) {
            item = { kind: "track", path: row.trackPath }
        }
        if (item) {
            root.openProperties({ subject: rowType, title: row.label || "", items: [item] })
        }
    }

    function activateSelection() {
        if (root.deferUntilRowsMatchQuery("activate")) return
        const row = root.selectedRow()
        if (row) {
            root.activateRow(row)
        }
    }

    // Adds the selected result to the queue; the palette stays open for
    // more.
    function queueSelection() {
        if (root.deferUntilRowsMatchQuery("queue")) return
        const row = root.selectedRow()
        if (row) {
            root.queueRow(row)
        }
    }

    // Marks the selected result to play next; the palette stays open for
    // more.
    function playNextSelection() {
        if (root.deferUntilRowsMatchQuery("playNext")) return
        const row = root.selectedRow()
        if (row) {
            root.playNextRow(row)
        }
    }

    // Searches `query` instead: a recent search or a suggested spelling.
    function searchInstead(query) {
        if (!root.queryField) {
            return
        }
        root.queryField.text = String(query || "")
        root.focusQueryField(false)
    }
}
