// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    property bool open: false
    property bool loading: false
    property bool saving: false
    property bool dirty: false
    property string statusText: ""
    property string statusDetails: ""
    property var statusDetailSections: []
    property bool statusIsError: false
    property int selectedCount: 0
    property var operationFiles: []
    property ListModel tableModel: ListModel {}
    property bool hasRowErrors: false
    signal rowErrorsChanged()
    signal selectionChanged()
    signal bulkSummaryChanged()
    signal saveFinished(bool success)
    signal renameFinished()
    signal errorReported(string message)
    signal statusChanged()
    signal renamePreviewReady(var rows, string error)
    function openSelection(selections) { return false }
    function openForPaths(paths) { return false }
    function close() {}
    function reload() {}
    function save() { return false }
    function renameSelectedFiles() { return false }
    function previewRenameSelectedFiles() { return false }
    function renamePreviewedFiles() { return false }
    function setSelectedRows(rows) {}
    function selectedRows() { return [] }
    function selectRange(first, last) {}
    function toggleRowSelected(row) {}
    function selectAllRows() {}
    function loadedPaths() { return [] }
    function leadingRows(limit) { return [] }
    function bulkValue(field) { return "" }
    function bulkValueMixed(field) { return false }
    function extraValuesNote(field) { return "" }
    function bulkFieldChanged(field) { return false }
    function bulkOriginalValue(field) { return "" }
    function bulkOriginalValueMixed(field) { return false }
    function revertBulkField(field) {}
    function fieldChanged(field) { return false }
    function revertField(field) {}
    function applyBulkField(field, value) {}
    function applyBulkFieldToRows(rows, field, value) {}
    function setCell(row, field, value) {}
    function applyEnglishTitleCase(field) {}
    function applyFinnishCapitalize(field) {}
    function applyGenreCapitalize() {}
    function autoNumber(startingTrack, startingDisc, writeDiscNumbers, writeTotals, resetOnFolder, resetOnDiscChange) {}
}
