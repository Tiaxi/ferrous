// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components

Item {
    id: root

    required property var windowRoot
    required property bool viewerOpen
    required property bool useWholeScreenViewerMode
    required property string titleText
    required property var closeViewer
    required property var toggleInfoVisible
    required property var switchComparisonImage
    required property var openContextMenu
    required property var uiPalette
    // Actions whose shortcuts also work in the viewer.
    property var viewerActions: []
    // The app's errors. The viewer covers the main window's status bar, so
    // new ones show as a button that opens Recent Issues.
    property var errorController: null
    // The playing track and the playback clock's position text, for the
    // title strip.
    property var uiBridge: null
    property string positionText: "00:00"
    // Whether the image's details show, for the info button.
    property bool infoVisible: false
    // How far their column is shown and how wide it is once shown, which
    // the windowed plate gives way to.
    property real infoReveal: 0
    property real infoWidth: 0
    // The art's zoom, 1 when it fits, and what fits it again.
    property real zoomLevel: 1.0
    property var resetView: null
    // The art's pointer, which the areas over it that take a press for the
    // focus show, as they would show an arrow of their own.
    property int artCursorShape: Qt.ArrowCursor
    // A preview from Replace from iTunes, whose label and buttons are in
    // the image's details (AlbumArtSurface), which show throughout it: the
    // Image Details button hides meanwhile, and Escape goes back to the
    // results, as closeViewer does then.
    property bool previewActive: false
    // Whether the controls show a preview's: while the viewer is open, as
    // it is; closed, as it closed, while the viewer fades out (Back to
    // Results showed Image Details on the plate on the fade's first frame).
    property bool shownPreviewActive: false
    Binding {
        target: root
        property: "shownPreviewActive"
        value: root.previewActive
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    // Whether the title strip shows over the whole screen when the pointer
    // moves: the Preferences setting.
    property bool stripEnabled: true

    property alias popupHost: albumArtPopupHost
    // Whether the viewer in the main window shows: while it is open, and
    // while it fades out after it closes, when it still shows the art.
    readonly property bool popupShown: albumArtViewer.visible
    // The window of the viewer over the whole screen, and the item in it
    // that holds the album art; null until the viewer first opens there.
    readonly property Window fullscreenWindow: albumArtFullscreenWindowLoader.item
    readonly property Item windowHost: root.fullscreenWindow ? root.fullscreenWindow.host : null
    readonly property real popupWidth: albumArtViewer.width
    readonly property real popupHeight: albumArtViewer.height
    readonly property real wholeScreenWidth: root.fullscreenWindow ? root.fullscreenWindow.width : 0
    readonly property real wholeScreenHeight: root.fullscreenWindow ? root.fullscreenWindow.height : 0
    readonly property bool wholeScreenVisible: root.fullscreenWindow !== null
        && root.fullscreenWindow.visibility === Window.FullScreen
    readonly property bool wholeScreenOpen: root.viewerOpen && root.useWholeScreenViewerMode
    // How far down the controls reach over the whole screen, which the
    // details keep below: the title strip's height while it can show, or
    // with it turned off the corner plate's bottom, as in the window.
    readonly property real wholeScreenControlsBottom: !root.fullscreenWindow ? 0
        : root.stripEnabled ? root.fullscreenWindow.strip.implicitHeight
        : root.fullscreenWindow.corner.y + root.fullscreenWindow.corner.height
    // How far down the controls' plate in the main window reaches, from the
    // top of the art: its margin and its height, which follows the font.
    readonly property real popupControlsBottom: albumArtPopupControls.y + albumArtPopupControls.height
    // How far in from the art's right edge Close's centre is, on the plate
    // or in the strip, whose axis Copy Path under it shares.
    readonly property real closeAxisInset: !root.useWholeScreenViewerMode
        ? albumArtPopupControls.anchors.rightMargin + albumArtPopupControls.padding
            + root.uiPalette.toolButtonSize / 2
        : !root.fullscreenWindow ? -1
        : root.stripEnabled ? root.fullscreenWindow.strip.closeAxisInset
        : root.fullscreenWindow.corner.anchors.rightMargin + root.fullscreenWindow.corner.padding
            + root.fullscreenWindow.strip.buttonSize / 2
    // The size of Close, on the plate or in the strip (the corner plate over
    // the whole screen has the strip's), which Copy Path under it takes too.
    readonly property int closeButtonSize: root.useWholeScreenViewerMode && root.fullscreenWindow
        ? root.fullscreenWindow.strip.buttonSize : root.uiPalette.toolButtonSize
    property alias fullscreenControlsHideDelay: fullscreenControlsAutoHide.hideDelay
    readonly property bool fullscreenControlsVisible: fullscreenControlsAutoHide.controlsVisible
    // The controls as they fade: 1 shown, 0 hidden.
    readonly property real fullscreenControlsLevel: fullscreenControlsAutoHide.level

    // Whether `item` is inside `scope`.
    function isInside(item, scope) {
        for (let parentItem = item; parentItem; parentItem = parentItem.parent) {
            if (parentItem === scope) {
                return true
            }
        }
        return false
    }

    // The viewer's controls hide while the pointer rests, as the
    // visualization viewer's do: over the whole screen the title strip, in
    // the main window the corner plate (it stayed while the
    // visualization viewer's hid). They stay while one of them has keyboard
    // focus.
    Components.FullscreenControlsAutoHide {
        id: fullscreenControlsAutoHide
        objectName: "albumArtFullscreenControlsAutoHide"
        active: root.viewerOpen
        held: root.wholeScreenOpen
            ? root.fullscreenWindow !== null && (root.fullscreenWindow.strip.focusInside
                || root.fullscreenWindow.corner.visible
                    && root.isInside(root.fullscreenWindow.activeFocusItem, root.fullscreenWindow.corner)
                    && root.fullscreenWindow.activeFocusItem.focusReason !== Qt.MouseFocusReason)
            : albumArtViewer.visible && root.windowRoot !== null
                && root.isInside(root.windowRoot.activeFocusItem, albumArtPopupControls)
                // Focus from a click doesn't hold them, as in the
                // visualization viewer's plate.
                && root.windowRoot.activeFocusItem.focusReason !== Qt.MouseFocusReason
        // The focus a click gave one of them goes to the art as they hide,
        // as a press on the art takes it.
        onHiding: {
            if (!root.inControls(root.focusedItem)) {
                return
            }
            if (root.wholeScreenOpen) {
                root.fullscreenWindow.viewFocus.forceActiveFocus(Qt.MouseFocusReason)
            } else {
                albumArtPopupViewFocus.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
    }
    // The item with keyboard focus in the viewer's window.
    readonly property Item focusedItem: root.wholeScreenOpen
        ? (root.fullscreenWindow !== null ? root.fullscreenWindow.activeFocusItem : null)
        : (root.windowRoot !== null ? root.windowRoot.activeFocusItem : null)
    // Whether `item` is in the controls that hide.
    function inControls(item) {
        if (item === null) {
            return false
        }
        return root.wholeScreenOpen
            ? root.fullscreenWindow !== null && (root.isInside(item, root.fullscreenWindow.strip)
                || root.isInside(item, root.fullscreenWindow.corner))
            : root.isInside(item, albumArtPopupControls)
    }
    // A click on one of them as they fade, with the pointer still, brings
    // them back, as a move does: they hide again after the delay, and its
    // focus goes to the art then, not left in them as they turn off.
    onFocusedItemChanged: {
        if (!root.fullscreenControlsVisible && root.inControls(root.focusedItem)) {
            fullscreenControlsAutoHide.wake()
        }
    }

    // Made the first time the viewer opens over the whole screen and kept,
    // hidden while the viewer is closed, as the visualization viewer's is.
    onWholeScreenOpenChanged: {
        if (root.wholeScreenOpen) {
            albumArtFullscreenWindowLoader.active = true
        }
    }

    onViewerOpenChanged: Qt.callLater(root.syncPresentation)
    // A preview shows the viewer's controls and takes the keys from the
    // dialog it came from, before that dialog closes: a dialog that closes
    // with the keys gives them back as its fade-out ends, to the window
    // rather than to the viewer. A viewer that opens for the preview takes
    // them as it shows.
    onPreviewActiveChanged: {
        if (root.previewActive) {
            fullscreenControlsAutoHide.wake()
            root.focusView()
        }
    }
    onUseWholeScreenViewerModeChanged: {
        if (root.viewerOpen) {
            Qt.callLater(root.syncPresentation)
        }
    }

    function syncPresentation() {
        if (root.viewerOpen && !root.useWholeScreenViewerMode) {
            if (!albumArtViewer.visible) {
                albumArtViewer.open()
            }
        } else if (albumArtViewer.visible) {
            albumArtViewer.close()
        }
        if (root.wholeScreenOpen && root.fullscreenWindow) {
            root.fullscreenWindow.requestActivate()
            root.focusView()
        }
    }

    function focusFullscreen() {
        if (root.wholeScreenVisible) {
            root.fullscreenWindow.focusSink.forceActiveFocus()
        }
    }

    // Gives the art the keys, away from the button that last had them, as
    // the viewer opens and as a preview begins: Space plays and pauses.
    function focusView() {
        if (root.wholeScreenVisible) {
            root.fullscreenWindow.viewFocus.forceActiveFocus()
        } else if (albumArtViewer.visible) {
            albumArtPopupViewFocus.forceActiveFocus()
        }
    }

    Component.onCompleted: {
        if (root.wholeScreenOpen) {
            albumArtFullscreenWindowLoader.active = true
        }
        Qt.callLater(root.syncPresentation)
    }

    // Sees a press on the art and where it moves, whatever takes it, for a
    // drag to count as pointer activity. It is on the area over the art
    // that has every press first: the art, which takes it, keeps it from
    // handlers on what is under it.
    component DragWatch: PointHandler {
        acceptedButtons: Qt.AllButtons
        onActiveChanged: fullscreenControlsAutoHide.pressTracked(
            active, point.scenePosition, point.scenePressPosition)
        onPointChanged: fullscreenControlsAutoHide.pressTracked(
            active, point.scenePosition, point.scenePressPosition)
    }

    // The info toggle: the tint while the details show, the ring only for
    // keyboard focus. Hidden during a preview, whose details always show,
    // it takes no room.
    component InfoButton: Components.ViewerToolButton {
        visible: !root.shownPreviewActive
        width: visible ? implicitWidth : 0
        uiPalette: root.uiPalette
        // Checked follows the viewer, which the I key toggles too.
        checked: root.infoVisible
        text: I18n.i18nc("@action:button", "Image Details")
        toolTipText: I18n.i18nc("@info:tooltip %1 is the key", "Image Details (%1)", "I")
        icon.name: "documentinfo"
        Accessible.checkable: true
        Accessible.checked: root.infoVisible
        onClicked: root.toggleInfoVisible()
    }

    Popup {
        id: albumArtViewer
        objectName: "albumArtViewerPopup"
        parent: Overlay.overlay
        x: 0
        y: 0
        width: root.windowRoot.width
        height: root.windowRoot.height
        modal: true
        focus: true
        padding: 0
        closePolicy: Popup.CloseOnEscape
        visible: root.viewerOpen && !root.useWholeScreenViewerMode
        // It opens on a short fade that eases out, 0.9 short durations,
        // as the spectrogram viewer does, and closes on the same fade from
        // where it is; at once with Plasma's animations off. Over 1.5 short
        // durations the queue's rows read through the cover for some 75 ms,
        // as two views over each other; the style's S-curve left it under
        // 5 % for its first 70 ms, and Escape had no visible answer for its
        // first 50 to 70 ms.
        enter: Transition {
            NumberAnimation {
                property: "opacity"
                from: 0
                to: 1
                duration: Math.round(Kirigami.Units.shortDuration * 0.9)
                easing.type: Easing.OutCubic
            }
        }
        exit: Transition {
            NumberAnimation {
                property: "opacity"
                to: 0
                duration: Math.round(Kirigami.Units.shortDuration * 0.9)
                easing.type: Easing.OutCubic
            }
        }

        // Takes the keys of the viewer's items. During a preview, Escape goes
        // back to the results: closeViewer then leaves the viewer open if it
        // was before, so the popup does not close for it.
        contentItem: FocusScope {
            focus: true
            // The floor, the art, its details and the plate fade as one
            // picture on the window under them: each at the popup's opacity
            // alone, the floor showed through the art, whose middle was 13 %
            // darker than the mix of the fade's ends. Only while it fades.
            layer.enabled: albumArtViewer.opacity > 0 && albumArtViewer.opacity < 1
            // Any key brings the controls back, so Tab reaches them.
            Keys.onPressed: function(event) {
                fullscreenControlsAutoHide.wake()
                event.accepted = false
            }
            Keys.onEscapePressed: function(event) {
                event.accepted = root.previewActive
                if (root.previewActive) {
                    root.closeViewer()
                }
            }

            // The pointer anywhere in the viewer brings the controls back.
            HoverHandler {
                id: artPaneHover
            }
            // The handler's point changes at every frame of playback, with
            // the pointer at rest (#907).
            HoverPosition {
                handler: artPaneHover
                onScenePositionChanged: fullscreenControlsAutoHide.pointerMoved(
                    scenePosition.x, scenePosition.y)
            }

            // Takes focus from the viewer's buttons when the art is pressed,
            // as the whole screen's does.
            Item {
                id: albumArtPopupViewFocus
                objectName: "albumArtPopupViewFocus"
                focus: true
            }
        }

        Components.ActionShortcuts {
            actions: root.viewerActions
            active: albumArtViewer.visible
        }

        Shortcut {
            sequence: "I"
            context: Qt.WindowShortcut
            enabled: albumArtViewer.visible
            onActivated: root.toggleInfoVisible()
        }

        Shortcut {
            sequences: ["Menu", "Shift+F10"]
            context: Qt.WindowShortcut
            enabled: albumArtViewer.visible
            onActivated: root.openContextMenu()
        }

        Shortcut {
            sequence: "Left"
            context: Qt.WindowShortcut
            enabled: albumArtViewer.visible
            onActivated: root.switchComparisonImage()
        }

        Shortcut {
            sequence: "Right"
            context: Qt.WindowShortcut
            enabled: albumArtViewer.visible
            onActivated: root.switchComparisonImage()
        }

        // The popup is kept: it opens with the art's focus, not that of the
        // button that had it as it last closed.
        onAboutToShow: albumArtPopupViewFocus.focus = true

        onClosed: {
            if (root.viewerOpen && !root.useWholeScreenViewerMode) {
                root.closeViewer()
                // Back from a preview to a viewer that stays open.
                if (root.viewerOpen) {
                    Qt.callLater(root.syncPresentation)
                }
            }
        }

        // Nothing of its own: the art's surface, which is in the popup while
        // it shows, fading in and out too, has the media surface's black
        // floor, in both themes, in the content's layer. A second floor here
        // doubled it as the popup faded, outside that layer: two floors at
        // half opacity left a quarter of the window, and as the viewer
        // opened the window went dark before the art came in, a blink of
        // 33 ms.
        background: Item {
            objectName: "albumArtPopupBackground"
        }

        // The art, under the controls' plate.
        Item {
            anchors.fill: parent

            Item {
                id: albumArtPopupHost
                anchors.fill: parent
            }

            // A press anywhere on the art takes the focus from the viewer's
            // buttons, so Space plays and pauses again, then goes on to the
            // art.
            MouseArea {
                anchors.fill: parent
                z: 1
                cursorShape: root.artCursorShape
                acceptedButtons: Qt.AllButtons
                onPressed: function(mouse) {
                    albumArtPopupViewFocus.forceActiveFocus(Qt.MouseFocusReason)
                    mouse.accepted = false
                }

                DragWatch {}
            }
        }

        // The window's title names the viewer, so it has no title strip:
        // its controls are on a plate in the top right corner, on the art,
        // 8 px in from the corner with 4 px around its buttons, as the
        // visualization viewer's plate and the title strip's buttons are
        // (5 px in with 2 px around them, it was jammed into the corner).
        // The plate is sized from the controls, which place themselves at
        // once, rather than by the plate's Row, which would wait for the
        // next frame. As the visualization viewer's corner plate, it shows
        // at once, so the key that brings the controls back can move focus
        // to them, fades out on the controls' level, and hidden it takes no
        // pointer.
        Item {
            id: albumArtPopupControls
            objectName: "albumArtPopupControls"
            z: 20
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: Kirigami.Units.largeSpacing
            readonly property real padding: 4
            implicitWidth: popupControls.implicitWidth + 2 * padding
            implicitHeight: popupControls.implicitHeight + 2 * padding
            opacity: root.fullscreenControlsLevel
            visible: root.fullscreenControlsVisible || root.fullscreenControlsLevel > 0

            HoverHandler {
                id: popupControlsHover
            }
            // The handler's point changes at every frame of playback, with
            // the pointer at rest (#907).
            HoverPosition {
                handler: popupControlsHover
                onScenePositionChanged: fullscreenControlsAutoHide.pointerMoved(
                    scenePosition.x, scenePosition.y)
            }

            // With the details' column under the whole of it, the plate is
            // no box: the column is its colour, and holds the buttons (it
            // drew a box inside the column). It fades as the column comes
            // under it, and still takes the presses between its buttons.
            // Wider than the column, it is over the art too, and stays.
            Components.PlotPlate {
                readonly property bool overColumn:
                    albumArtPopupControls.width + albumArtPopupControls.anchors.rightMargin <= root.infoWidth
                anchors.fill: parent
                fadeLevel: overColumn ? 1 - root.infoReveal : 1
                plotColors: root.uiPalette.mediaPlot
                uiPalette: root.uiPalette
                takesPointer: true
                Accessible.ignored: true
            }

            Components.ViewerControls {
                id: popupControls
                x: albumArtPopupControls.padding
                y: albumArtPopupControls.padding
                uiPalette: root.uiPalette
                closeButtonName: "albumArtPopupCloseButton"
                plotColors: root.uiPalette.mediaPlot
                platePadding: albumArtPopupControls.padding
                // The plate's 1 px edge is outside it.
                edgeBelow: albumArtPopupControls.padding + 1
                dividers: true
                closeDivided: true
                zoomLevel: root.zoomLevel
                resetView: root.resetView
                resetToolTip: I18n.i18nc("@info:tooltip", "Fit the Image to the Window")
                errorController: root.errorController
                closeViewer: root.closeViewer

                InfoButton {
                    objectName: "albumArtPopupInfoButton"
                    plotColors: popupControls.plotColors
                }
            }
        }
    }

    Loader {
        id: albumArtFullscreenWindowLoader
        objectName: "albumArtFullscreenWindowLoader"
        active: false

        sourceComponent: Component {
            Window {
                id: albumArtFullscreenWindow
                objectName: "albumArtFullscreenWindow"
                readonly property Item host: albumArtWindowHost
                readonly property Item focusSink: albumArtFullscreenFocusSink
                readonly property Item viewFocus: albumArtFullscreenViewFocus
                readonly property Item strip: albumArtStrip
                readonly property Item corner: albumArtFullscreenCorner
                screen: root.windowRoot.screen
                transientParent: root.windowRoot
                modality: Qt.ApplicationModal
                flags: Qt.Window | Qt.FramelessWindowHint
                visibility: root.viewerOpen && root.useWholeScreenViewerMode
                    ? Window.FullScreen
                    : Window.Hidden
                color: root.uiPalette.mediaPlot.plotBg
                title: root.titleText

                // Hidden with the keyboard, it gives it back to the main
                // window, as the app's dialogs do: a platform that left it on
                // the hidden window left the viewer that opens next in the
                // main window without the keys, so Escape did nothing (#736).
                onVisibilityChanged: function() {
                    if (albumArtFullscreenWindow.visibility === Window.FullScreen) {
                        requestActivate()
                        root.focusView()
                    } else if (albumArtFullscreenWindow.visibility === Window.Hidden
                            && albumArtFullscreenWindow.active && root.windowRoot.visible) {
                        root.windowRoot.requestActivate()
                    }
                }

                onClosing: function(close) {
                    if (root.viewerOpen && root.useWholeScreenViewerMode) {
                        root.closeViewer()
                        // Back from a preview to a viewer that stays open.
                        close.accepted = !root.viewerOpen
                    }
                }

                Shortcut {
                    sequence: "I"
                    context: Qt.WindowShortcut
                    enabled: albumArtFullscreenWindow.visibility === Window.FullScreen
                    onActivated: root.toggleInfoVisible()
                }

                // The whole viewer: its keys reach every control in it, in
                // the strip and in the details beside the art alike.
                FocusScope {
                    id: albumArtFullscreenFocusSink
                    objectName: "albumArtFullscreenFocusScope"
                    anchors.fill: parent
                    focus: albumArtFullscreenWindow.visibility === Window.FullScreen

                    // Takes focus from the strip when the art is pressed.
                    Item {
                        id: albumArtFullscreenViewFocus
                        objectName: "albumArtFullscreenViewFocus"
                        focus: true
                    }

                    // The pointer anywhere in the viewer brings the strip
                    // back; the art keeps its own hover.
                    HoverHandler {
                        id: fullscreenViewerHover
                    }
                    // The handler's point changes at every frame of
                    // playback, with the pointer at rest (#907).
                    HoverPosition {
                        handler: fullscreenViewerHover
                        onScenePositionChanged: fullscreenControlsAutoHide.pointerMoved(
                            scenePosition.x, scenePosition.y)
                    }

                    // Any key brings the strip back, so Tab reaches it.
                    Keys.onPressed: function(event) {
                        if (event.key === Qt.Key_Escape) {
                            event.accepted = true
                            root.closeViewer()
                            return
                        }
                        fullscreenControlsAutoHide.wake()
                        if (event.key === Qt.Key_Left || event.key === Qt.Key_Right) {
                            event.accepted = true
                            root.switchComparisonImage()
                        } else if (event.key === Qt.Key_Menu
                                || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
                            event.accepted = true
                            root.openContextMenu()
                        }
                    }

                    // The art, over the whole window: the title strip is
                    // drawn over its top edge.
                    Item {
                        anchors.fill: parent

                        Item {
                            id: albumArtWindowHost
                            anchors.fill: parent
                        }

                        // A press anywhere on the art takes the focus from
                        // the strip, so it can hide again, then goes on to
                        // the art.
                        MouseArea {
                            anchors.fill: parent
                            z: 1
                            cursorShape: root.artCursorShape
                            acceptedButtons: Qt.AllButtons
                            onPressed: function(mouse) {
                                albumArtFullscreenViewFocus.forceActiveFocus(Qt.MouseFocusReason)
                                mouse.accepted = false
                            }

                            DragWatch {}
                        }
                    }

                    // With the strip turned off, Image Details, the zoom
                    // and Close are on a plate in the corner, the strip's
                    // own buttons on its scale, as the visualization
                    // viewer's are (without it, a pointer had no way out
                    // in sight, and no way to the details). Over the
                    // details' column, which is its colour, it draws no
                    // box, as the plate in the window.
                    Components.ViewerCornerControls {
                        id: albumArtFullscreenCorner
                        objectName: "albumArtFullscreenCorner"
                        readonly property bool overColumn:
                            albumArtFullscreenCorner.width + albumArtFullscreenCorner.anchors.rightMargin <= root.infoWidth
                        z: 1
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.margins: Kirigami.Units.largeSpacing
                        available: !root.stripEnabled
                        closeButtonName: "albumArtFullscreenCornerCloseButton"
                        viewerIconSize: albumArtStrip.iconSize
                        viewerButtonSize: albumArtStrip.buttonSize
                        readoutPointSize: albumArtStrip.textPointSize
                        plotColors: root.uiPalette.mediaPlot
                        uiPalette: root.uiPalette
                        plateLevel: overColumn ? 1 - root.infoReveal : 1
                        controlsVisible: root.fullscreenControlsVisible
                        controlsLevel: root.fullscreenControlsLevel
                        pointerActivity: fullscreenControlsAutoHide.pointerMoved
                        zoomLevel: root.zoomLevel
                        resetView: root.resetView
                        resetToolTip: I18n.i18nc("@info:tooltip", "Fit the Image to the Screen")
                        errorController: root.errorController
                        closeViewer: root.closeViewer

                        InfoButton {
                            objectName: "albumArtFullscreenCornerInfoButton"
                            plotColors: albumArtFullscreenCorner.plotColors
                        }
                    }

                    Components.ViewerStrip {
                        id: albumArtStrip
                        objectName: "albumArtFullscreenStrip"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        z: 1
                        uiPalette: root.uiPalette
                        // The art is on the media surface's black, as the
                        // spectrogram is, in both themes.
                        plotColors: root.uiPalette.mediaPlot
                        uiBridge: root.uiBridge
                        positionText: root.positionText
                        closeButtonName: "albumArtFullscreenCloseButton"
                        // The zoom and Close set off, as on the plate in the
                        // window and in the visualization viewer.
                        dividers: true
                        closeDivided: true
                        controlsVisible: root.fullscreenControlsVisible
                        controlsLevel: root.fullscreenControlsLevel
                        available: root.stripEnabled
                        pointerActivity: fullscreenControlsAutoHide.pointerMoved
                        zoomLevel: root.zoomLevel
                        resetView: root.resetView
                        resetToolTip: I18n.i18nc("@info:tooltip", "Fit the Image to the Screen")
                        errorController: root.errorController
                        closeViewer: root.closeViewer

                        InfoButton {
                            objectName: "albumArtFullscreenInfoButton"
                            plotColors: albumArtStrip.plotColors
                        }
                    }
                }
            }
        }
    }
}
