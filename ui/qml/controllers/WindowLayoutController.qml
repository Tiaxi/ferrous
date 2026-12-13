// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Window 2.15

// The main window's layout: its geometry, whether it is maximized, the
// shares of the library pane and the queue, whether they are locked, the
// visualization mode, and whether the queue follows the current track. The backend saves it with
// the settings and sends it back at startup. The window waits for it,
// hidden, so that it opens as it was without a visible jump, but only for
// `layoutDeadlineMs`: settings on a slow or hung drive must not keep the
// window from opening, which it does then with the default layout.
QtObject {
    id: root

    required property var uiBridge
    required property var window
    required property var viewerController
    required property var queueController

    // How long the window waits for the saved layout before it opens.
    property int layoutDeadlineMs: 1000
    // Set once the window has been shown, with the saved layout or without.
    property bool settled: false
    // What was saved, as the backend sent it; see
    // BridgeClient::savedWindowLayout. Set before the window is shown, and
    // left empty if it did not come in time.
    property var saved: ({})
    readonly property bool hasSavedGeometry: root.saved.width !== undefined
    readonly property int initialWidth: root.hasSavedGeometry ? root.saved.width : 1600
    readonly property int initialHeight: root.hasSavedGeometry ? root.saved.height : 980
    readonly property bool initiallyMaximized: root.saved.maximized === true
    readonly property int initialVisualizationMode: root.saved.visualizationMode >= 1 && root.saved.visualizationMode <= 3 ? root.saved.visualizationMode : 0
    readonly property bool initialFollowCurrentTrack: root.saved.followCurrentTrack !== false

    // The share of the split's width the library pane takes, and of the
    // height the queue shares with the visualization, as the user last
    // dragged them; 0 until then, for the default sizes. A share rather
    // than a size, so the panes keep their proportions as the window is
    // resized.
    property real sidebarWidthRatio: root.saved.sidebarWidthRatio !== undefined
        ? root.saved.sidebarWidthRatio
        : 0
    property real queueHeightRatio: root.saved.queueHeightRatio !== undefined
        ? root.saved.queueHeightRatio
        : 0

    // View › Lock Panes: the seams between the panes are not dragged, so
    // the shares stay as they are; the window still shares its space out
    // by them as it is resized.
    property bool panesLocked: root.saved.panesLocked === true

    // The window's geometry when it was last neither maximized, minimized,
    // nor fullscreen: what it returns to, and what is saved.
    property rect normalGeometry: root.hasSavedGeometry
        ? Qt.rect(root.saved.x, root.saved.y, root.saved.width, root.saved.height)
        : Qt.rect(0, 0, 0, 0)
    // Whether the window was maximized when it was last shown, rather than
    // minimized: what is saved while it is minimized.
    property bool maximizedWhenShown: root.saved.maximized === true

    // Show the window with the saved layout if the backend has sent it, or
    // once it does, or with the default layout at the deadline.
    function showWindow() {
        if (root.uiBridge.hasSavedWindowLayout()) {
            root.showWith(root.uiBridge.savedWindowLayout())
        } else {
            root._deadline.start()
        }
    }

    function showWith(layout) {
        if (root.settled) {
            // Too late: the window opened without it.
            return
        }
        root.settled = true
        root._deadline.stop()
        root.saved = layout
        if (root.hasSavedGeometry) {
            root.window.x = layout.x
            root.window.y = layout.y
        }
        if (root.initiallyMaximized) {
            root.window.showMaximized()
        } else {
            root.window.show()
        }
    }

    property Timer _deadline: Timer {
        interval: root.layoutDeadlineMs
        onTriggered: root.showWith(({}))
    }

    property Connections _bridgeConnections: Connections {
        target: root.uiBridge
        ignoreUnknownSignals: true
        function onSavedWindowLayoutRead() {
            root.showWith(root.uiBridge.savedWindowLayout())
        }
    }

    function clamp(value, minimum, maximum) {
        return Math.max(minimum, Math.min(maximum, value))
    }

    // The library pane's least width at `fontScale` (UiPalette.fontScale):
    // 250 px with the default font, and wider with a larger one, so that its
    // names and the now-playing lines keep more than a few characters: 360 px
    // at 24 pt.
    function sidebarMinimumWidth(fontScale) {
        return Math.max(250, Math.round(150 * fontScale))
    }

    // The library pane's width in a split `splitWidth` wide before the user
    // drags it: 22.5% of it, 260 px in a 1000 px window and 360 px in a
    // 1600 px one with the default font. With a larger font the share grows
    // with the font's square root, between bounds that grow with it: at
    // 24 pt, 360 px in a 1000 px window and 408 px in a 1600 px one, which
    // leave the queue its columns.
    // Where the window allows more with a larger font, the pane is the
    // 360 px of the default font or 22 grid units of the font, `gridUnit`
    // (UiPalette.gridUnit), whichever is more: a column as wide in
    // characters as the default one (408 px at 24 pt cut most
    // names). The window allows what leaves the panes after it
    // `otherWidth`, the queue with all its columns: at 24 pt nothing more
    // in a 1600 px window, where Album would drop, some 640 px in a
    // 1920 px one, and the whole 968 px from about 2250 px.
    function sidebarDefaultWidth(splitWidth, fontScale, gridUnit, otherWidth) {
        const least = Math.max(260, Math.round(150 * fontScale))
        const most = Math.max(360, Math.round(170 * fontScale))
        const width = root.clamp(Math.round(splitWidth * 0.225 * Math.sqrt(fontScale)), least, most)
        if (!(fontScale > 1) || !(gridUnit > 0) || !(otherWidth > 0)) {
            return width
        }
        const column = Math.max(360, 22 * gridUnit)
        return Math.max(width, Math.min(column, Math.floor(splitWidth - otherWidth)))
    }

    // The library pane's width in a split `splitWidth` wide, leaving the
    // pane after it `otherMinimum`.
    function sidebarWidth(splitWidth, minimum, otherMinimum, defaultWidth) {
        const preferred = root.sidebarWidthRatio > 0
            ? splitWidth * root.sidebarWidthRatio
            : defaultWidth
        return Math.round(root.clamp(preferred, minimum, Math.max(minimum, splitWidth - otherMinimum)))
    }

    // The share of the right column the visualization takes before the
    // user drags the split: a little under half, so the window reads as an
    // instrument with a queue rather than a playlist with a footer (at
    // 0.42 the pane was a 320 px band at 1600 by 1000). It is 405 px
    // there, and a little more, as the queue keeps whole rows (queueHeight):
    // 411 px, the queue ending on the line of the library's header beside
    // it (at 0.47, once the transport's band held the seek bar's time, it
    // ended a row short of that line).
    readonly property real visualizationDefaultShare: 0.46
    // The rows, its header among them, the queue keeps by default before
    // the visualization has its share, as with a large font in a short
    // window, where the visualization then has its minimum.
    readonly property int queueDefaultRows: 7

    // The queue's height in a split `splitHeight` high before the user drags
    // it, for rows `rowHeight` high.
    function queueDefaultHeight(splitHeight, rowHeight) {
        return Math.max(splitHeight * (1 - root.visualizationDefaultShare),
                        root.queueDefaultRows * rowHeight)
    }

    // The queue's height in a split `splitHeight` high, leaving the
    // visualization `otherMinimum`. Before the user drags the split, the
    // queue's list, `listTop` down the pane, is a whole number of its rows,
    // `rowPitch` high, and the visualization takes what is left over (a
    // row was cut at the seam); a dragged split stays where it was put.
    function queueHeight(splitHeight, minimum, otherMinimum, defaultHeight, listTop, rowPitch) {
        const most = Math.max(minimum, splitHeight - otherMinimum)
        if (root.queueHeightRatio > 0) {
            return Math.round(root.clamp(splitHeight * root.queueHeightRatio, minimum, most))
        }
        const height = Math.round(root.clamp(defaultHeight, minimum, most))
        if (!(rowPitch > 0) || !(listTop >= 0) || height <= listTop) {
            return height
        }
        const down = listTop + Math.floor((height - listTop) / rowPitch) * rowPitch
        if (down >= minimum) {
            return down
        }
        // Rounding down would take the queue under its minimum.
        return down + rowPitch <= most ? down + rowPitch : height
    }

    // A handle was dragged to give the pane `size` of `splitSize`.
    function noteSidebarWidth(size, splitSize) {
        if (splitSize > 0 && size > 0) {
            root.sidebarWidthRatio = size / splitSize
            root.persist()
        }
    }

    function noteQueueHeight(size, splitSize) {
        if (splitSize > 0 && size > 0) {
            root.queueHeightRatio = size / splitSize
            root.persist()
        }
    }

    function setPanesLocked(locked) {
        if (root.panesLocked !== locked) {
            root.panesLocked = locked
            root.persist()
        }
    }

    function noteWindowGeometry() {
        if (root.window.visibility === Window.Windowed) {
            root.normalGeometry = Qt.rect(
                root.window.x, root.window.y, root.window.width, root.window.height)
        }
    }

    function layout() {
        const geometry = root.normalGeometry
        const result = {
            "maximized": root.maximizedWhenShown,
            "visualizationMode": root.viewerController.visualizationMode,
            "followCurrentTrack": root.queueController.autoCenterSelection,
            "panesLocked": root.panesLocked
        }
        if (geometry.width > 0 && geometry.height > 0) {
            result.x = geometry.x
            result.y = geometry.y
            result.width = geometry.width
            result.height = geometry.height
        }
        if (root.sidebarWidthRatio > 0) {
            result.sidebarWidthRatio = root.sidebarWidthRatio
        }
        if (root.queueHeightRatio > 0) {
            result.queueHeightRatio = root.queueHeightRatio
        }
        return result
    }

    // Hand the layout to the backend, which saves it with the settings.
    function persist() {
        root.noteWindowGeometry()
        root.uiBridge.setWindowLayout(root.layout())
    }

    property Connections _windowConnections: Connections {
        target: root.window
        function onXChanged() { root.noteWindowGeometry() }
        function onYChanged() { root.noteWindowGeometry() }
        function onWidthChanged() { root.noteWindowGeometry() }
        function onHeightChanged() { root.noteWindowGeometry() }
        function onVisibilityChanged() {
            const visibility = root.window.visibility
            if (visibility === Window.Windowed || visibility === Window.Maximized) {
                root.maximizedWhenShown = visibility === Window.Maximized
                root.persist()
            } else if (visibility === Window.FullScreen) {
                root.maximizedWhenShown = false
            }
        }
    }

    property Connections _viewerConnections: Connections {
        target: root.viewerController
        function onVisualizationModeChanged() { root.persist() }
    }

    property Connections _queueConnections: Connections {
        target: root.queueController
        function onAutoCenterSelectionChanged() { root.persist() }
    }
}
