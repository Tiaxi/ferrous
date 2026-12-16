// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Test controls and recorded calls, separate from the API checked against BridgeClient.
QtObject {
    // What saveStateBeforeQuit fails with, as BridgeClient's
    // quitSaveFailureMap gives it; null for a save that succeeds.
    property var stateSaveFailure: null
    // Leaves saveStateBeforeQuit unanswered, so tests can answer it
    // with stateSaveFinished in the order they choose.
    property bool holdStateSaveAnswers: false
    property int lastStateSaveRequestId: 0
    // Where the latest seek went, or -1 before any.
    property real lastSeekSeconds: -1
    property int toggleCount: 0
    property real scrubStart: -1
    property real scrubRate: 0
    property int spectralPlotTag: 0
    property var queueSearchQueries: []
    // The queue edits asked for, for tests.
    property var queueCommands: []
    // The rows marked to play next, by row, with their places; see
    // BridgeClient.
    property var playNextPlaces: ({})
    // The library's Play Next calls, for tests.
    property int playedNextLibraryItems: 0
    // The tracks shown in the library, for tests.
    property var shownInLibrary: []
    // Counts the copies, for tests; there is no log here.
    property int diagnosticsCopiesWithoutPaths: 0
}
