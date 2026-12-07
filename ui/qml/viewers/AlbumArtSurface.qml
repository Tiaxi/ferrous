// SPDX-License-Identifier: GPL-3.0-or-later

import QtCore
import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../logic/BreakableText.js" as BreakableText
import "../logic/KeyUtils.js" as KeyUtils
import "../logic/PathUtils.js" as PathUtils
import "../logic/WheelUtils.js" as WheelUtils

// The album art viewer's view: the art on black, fitted, zoomed and
// panned; while `infoVisible`, a column of the image's details, about 40
// characters wide, 280 px with its 1 px seam at the default font, up to
// 320 px in a wide view, over its right edge. The view is a media surface, dark in both themes, as the
// spectrogram viewer is (UiPalette's mediaPlot): the art on the plot's
// floor, the details on its strip colour, in the plot's text colours.
// Over the whole screen, the details are a step larger, read from further
// away. While they show, the art fits the space left of their seam, centred
// there (centred in the whole view, it was off-centre in what the
// details leave of it), and keeps its zoom and pan; it glides there as
// they come in, and back as they go.
// During a preview from Replace from iTunes, the details go on with what the
// preview shows, and its buttons, as a dialog's, Back to Results and, for a
// candidate, Apply, stand under the choice of the two images, over a rule
// before the image's details. The art then keeps 24 px clear of the view's
// edge and of the details' seam.
Item {
    id: root

    required property bool viewerOpen
    required property string viewerSource
    required property bool infoVisible
    required property int initialViewToken
    required property int viewerDecodeWidth
    required property int viewerDecodeHeight
    required property var replaceFromItunesAction
    required property var currentTrackItunesArtworkDisabledReason
    required property var closeViewer
    required property var focusFullscreen
    required property bool comparisonModeAvailable
    required property var uiPalette
    // Whether the viewer is over the whole screen: the details' text is
    // then a step larger, 1.2 times the window's, as the title strip's
    // over them, the file's name 16 px, and their column at least as much
    // wider, 336 px with its seam, and as wide as a preview's.
    property bool fullscreen: false
    // The colours of the view, dark in both themes.
    readonly property var plot: root.uiPalette.mediaPlot
    readonly property real infoScale: root.fullscreen ? root.uiPalette.fullscreenTextScale : 1
    // The details on the app's type scale (all at the body size, they read
    // crammed): the values at the body size and the labels at
    // the small size, 13 px and 12 px with the default 10 pt font; each
    // row a list row's height, 26 px with it (UiPalette.rowHeight): a line
    // of the values' text and a small spacing above and below it; and
    // 16 px in from the column's edges, more with a larger font.
    readonly property real infoPointSize: root.uiPalette.basePointSize * root.infoScale
    readonly property real infoLabelPointSize: root.uiPalette.smallPointSize * root.infoScale
    readonly property real infoRowInset: Math.round(Kirigami.Units.smallSpacing * root.infoScale)
    readonly property real infoRowHeight: Math.round(infoValueMetrics.height) + 2 * root.infoRowInset
    // A line of text is as tall as its line height rounded up: the space
    // above and below a row's line makes up the rest of its height.
    readonly property real infoRowTopMargin: Math.floor((root.infoRowHeight - Math.ceil(infoValueMetrics.height)) / 2)
    readonly property real infoRowBottomMargin: root.infoRowHeight - Math.ceil(infoValueMetrics.height)
        - root.infoRowTopMargin
    readonly property real infoPadding: root.uiPalette.scaledSize(16)
    // The labels' column at its narrowest: 80 px at the default font.
    readonly property real infoLabelColumnMinimum: Math.round(root.uiPalette.scaledSize(80) * root.infoScale)
    // The glyph of a button in the details: 16 px, a step larger with
    // the larger text over the whole screen.
    readonly property int detailsIconSize: root.uiPalette.scaledSize(
        Math.round(Kirigami.Units.iconSizes.small * root.infoScale))
    // The details' heading, the file's name or, during a preview, which
    // image shows: in semibold, 1.15 times the details' text, 11.5 pt with
    // the default 10 pt font (at their size, it was set off from the rows by
    // its weight alone); over the whole screen, the details' size, as the
    // title strip's track title over it (at 1.35 times, 18 px, it outranked
    // that title).
    readonly property real infoTitlePointSize: root.fullscreen
        ? root.uiPalette.basePointSize * root.uiPalette.fullscreenTextScale
        : root.infoPointSize * 1.15
    // The image's details, from BridgeClient.cachedImageFileDetails: path,
    // fileName, width, height, fileSizeText, format, embeddedCover.
    property var fileInfo: ({})
    // The file's size, as the details' fileSizeText says it whole, in two
    // parts: rounded, such as "246 KiB", and the exact count, "(251,762
    // bytes)", which goes under it where the row cannot hold both; from the
    // size in bytes, as BridgeClient's formatBinaryFileSize words it. None
    // under 1 KiB, where the size is the count.
    function fileSizeParts(info) {
        const bytes = Number(info ? info.fileSizeBytes : NaN)
        if (!(bytes >= 1024)) {
            return []
        }
        const units = ["B", "KiB", "MiB", "GiB", "TiB"]
        let scaled = bytes
        let unit = 0
        while (scaled >= 1024 && unit < units.length - 1) {
            scaled /= 1024
            ++unit
        }
        return [
            I18n.i18nc("@info file size: size, unit such as MiB", "%1 %2",
                scaled.toLocaleString(Qt.locale(), "f", scaled >= 10 ? 0 : 1), units[unit]),
            // On a line of its own under the rounded size, where the row
            // cannot hold the two on one: 1,024 bytes or more, as
            // formatBinaryFileSize's whole text says.
            I18n.i18ncp("@info the exact file size in bytes, on a line under the rounded size",
                "%2 byte", "%2 bytes", bytes, bytes.toLocaleString(Qt.locale(), "f", 0))
        ]
    }
    // Where the image is from: "folder", "embedded" or "itunes".
    property string sourceKind: "folder"
    property var switchComparisonImage: function() {}
    // How far the details keep below the top, clear of controls over them.
    property real infoTopInset: 0
    // How far in from the view's right edge the centre of the viewer's
    // Close is, over the details, whose Copy Path shares its axis; -1 where
    // there is none, and Copy Path ends with the details.
    property real controlsAxisInset: -1
    // The size of that Close, which Copy Path takes, so the column's edge has
    // one size of buttons: at the details' scale where there is no Close.
    property int controlsButtonSize: Math.round(root.uiPalette.toolButtonSize * root.infoScale)
    // A preview from Replace from iTunes: what it shows, such as "iTunes
    // Artwork", and Back to Results, which closeViewer does then. With a
    // candidate, Apply iTunes Artwork calls applyPreview while
    // previewCanApply.
    property bool previewActive: false
    property string previewLabel: ""
    property bool previewHasCandidate: false
    property bool previewCanApply: false
    property var applyPreview: null
    readonly property alias imageStatus: albumArtImageFull.status
    // What the viewer shows of a preview and of a comparison: the state
    // above while the viewer is open; closed, the state it closed with, as
    // it fades out, as with the art, which stays the image it showed. (Back
    // to Results ended the preview as the fade began: its heading, Show
    // Current Album Art and its buttons went on the fade's first frame, and
    // the column narrowed, while the art faded.)
    property bool shownPreviewActive: false
    property string shownPreviewLabel: ""
    property bool shownPreviewHasCandidate: false
    property bool shownPreviewCanApply: false
    property bool shownComparisonModeAvailable: false
    Binding {
        target: root
        property: "shownPreviewActive"
        value: root.previewActive
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: root
        property: "shownPreviewLabel"
        value: root.previewLabel
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: root
        property: "shownPreviewHasCandidate"
        value: root.previewHasCandidate
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: root
        property: "shownPreviewCanApply"
        value: root.previewCanApply
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: root
        property: "shownComparisonModeAvailable"
        value: root.comparisonModeAvailable
        when: root.viewerOpen
        restoreMode: Binding.RestoreNone
    }
    // Whether the details are headed by which image shows, over its file.
    readonly property bool headedByImage: root.shownPreviewActive && root.shownPreviewLabel.length > 0
    // Whether the details are headed by a choice of the two images under
    // "Artwork Preview", comparing the current art with a candidate.
    readonly property bool comparing: root.headedByImage && root.shownComparisonModeAvailable
    // The art's pointer, which the area over it shows too: zoomed, an open
    // hand over the art, and a closed one while it is held to pan; the
    // arrow over the details and over the fitted art.
    readonly property int pointerCursorShape: root.zoom <= 1.0 ? Qt.ArrowCursor
        : (albumArtPanArea.pressedButtons & Qt.LeftButton) ? Qt.ClosedHandCursor
        : albumArtPanArea.containsMouse ? Qt.OpenHandCursor
        : Qt.ArrowCursor
    readonly property bool zoomed: root.zoom > 1.0
    // Showing or hiding the details is one reveal in three parts, at once
    // with Plasma's animations off. Their column never slides: its backing
    // and seam fade in where they rest, over 1.2 short durations (120 ms)
    // of OutCubic, and out over the same. Their text and buttons, which
    // stay where they rest too, fade in over 0.65 short durations from the
    // moment the backing is some 88 % there (60 ms in), so the first value
    // can be read while the art still moves (the column slid in empty and
    // its rows came together as the art settled, two events), and never
    // show on the art: hiding, they fade out at once, over half a short
    // duration, and the backing follows when they are half gone. The art
    // glides aside into the room they take, their reserve, over 2.3 short
    // durations, 230 ms, OutCubic both ways, no frame of it a fifth of the
    // way, so it settles into its place (unless eased, it jumped aside in
    // one frame; over 120 ms of OutCubic it went 91 % of the way in 43 ms
    // and still read as a jump, and over 150 ms of InOutQuad it stopped
    // short rather than settling): showing, from the first frame, under the
    // backing as it comes; hiding, with the backing's fade. Only showing or
    // hiding them in the open viewer is eased: the reserve follows the
    // view's size at once, as the zoom and the pan are, and a viewer that
    // opens with them shown or hidden (the controller sets them before it
    // opens it) has them at rest from its first frame. (They came in as it
    // opened, hidden, and so out of the Tab order, until the first step.)
    readonly property int infoRevealDuration: Math.round(Kirigami.Units.shortDuration * 2.3)
    readonly property int infoBackingDuration: Math.round(Kirigami.Units.shortDuration * 1.2)
    readonly property int infoTextFadeDuration: Math.round(Kirigami.Units.shortDuration * 0.65)
    // Hiding, the text's fade is quicker, and the backing and the art wait
    // for half of it.
    readonly property int infoTextHideDuration: Math.round(Kirigami.Units.shortDuration / 2)
    readonly property int infoHideSlideWait: Math.round(root.infoTextHideDuration / 2)
    // How far the art has glided aside for the details: 0 hidden, 1 shown.
    property real infoReveal: 0
    // How far the details' backing and seam show: 0 hidden, 1 shown.
    property real infoBackingLevel: 0
    // How far the details' text shows: 0 hidden, 1 shown.
    property real infoTextLevel: 0
    // How much of the backing shows before the text starts to come in on
    // it, rather than on the art through it.
    readonly property real infoTextBackingLevel: 0.875

    // When an OutCubic fade of `duration` from `from` to 1 is at `to`.
    function outCubicTimeTo(from, to, duration) {
        if (from >= to || duration <= 0) {
            return 0
        }
        return Math.ceil(duration * (1 - Math.cbrt((1 - to) / (1 - from))))
    }

    // Moves the details to where infoVisible has them: `animated`, with
    // animations on, from wherever they are (a toggle while they move
    // turns them back from there); at once otherwise.
    function moveInfo(animated) {
        infoShowMotion.stop()
        infoHideMotion.stop()
        const shown = root.infoVisible ? 1 : 0
        if (!animated || root.infoRevealDuration <= 0) {
            root.infoReveal = shown
            root.infoBackingLevel = shown
            root.infoTextLevel = shown
        } else if (root.infoVisible) {
            const backing = Math.round(root.infoBackingDuration * (1 - root.infoBackingLevel))
            infoShowSlide.duration = Math.round(root.infoRevealDuration * (1 - root.infoReveal))
            infoShowBacking.duration = backing
            infoShowFade.duration = Math.round(root.infoTextFadeDuration * (1 - root.infoTextLevel))
            // As soon as the backing is under the text, from wherever it is
            // (turned back as it hides, a trace of text may still show).
            infoShowFadeDelay.duration = root.outCubicTimeTo(root.infoBackingLevel, root.infoTextBackingLevel, backing)
            infoShowMotion.start()
        } else {
            infoHideFade.duration = Math.round(root.infoTextHideDuration * root.infoTextLevel)
            infoHideSlideDelay.duration = Math.round(root.infoHideSlideWait * root.infoTextLevel)
            infoHideBacking.duration = Math.round(root.infoBackingDuration * root.infoBackingLevel)
            infoHideSlide.duration = Math.round(root.infoRevealDuration * root.infoReveal)
            infoHideMotion.start()
        }
    }
    // Only a toggle in the open viewer moves them.
    onInfoVisibleChanged: root.moveInfo(root.viewerOpen)
    Component.onCompleted: root.moveInfo(false)

    ParallelAnimation {
        id: infoShowMotion
        NumberAnimation {
            id: infoShowSlide
            target: root
            property: "infoReveal"
            to: 1
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            id: infoShowBacking
            target: root
            property: "infoBackingLevel"
            to: 1
            easing.type: Easing.OutCubic
        }
        SequentialAnimation {
            PauseAnimation {
                id: infoShowFadeDelay
            }
            NumberAnimation {
                id: infoShowFade
                target: root
                property: "infoTextLevel"
                to: 1
                easing.type: Easing.OutCubic
            }
        }
    }

    ParallelAnimation {
        id: infoHideMotion
        NumberAnimation {
            id: infoHideFade
            target: root
            property: "infoTextLevel"
            to: 0
            easing.type: Easing.OutCubic
        }
        SequentialAnimation {
            PauseAnimation {
                id: infoHideSlideDelay
            }
            ParallelAnimation {
                NumberAnimation {
                    id: infoHideBacking
                    target: root
                    property: "infoBackingLevel"
                    to: 0
                    easing.type: Easing.OutCubic
                }
                NumberAnimation {
                    id: infoHideSlide
                    target: root
                    property: "infoReveal"
                    to: 0
                    easing.type: Easing.OutCubic
                }
            }
        }
    }
    // The details' width with their seam, in whole pixels, times how far
    // they are shown.
    readonly property real infoReserve: Math.round(root.infoReveal * (infoColumn.width + 1))
    // The details' width once shown, without their seam.
    readonly property real infoWidth: infoColumn.width
    // In a window, the art sits in a 16 px frame on every side, with the
    // details or without them (it met the view's top and bottom in a wide
    // window, and sat in a frame in a narrow one); over the whole screen it
    // fills it, edge to edge.
    readonly property real artFrame: root.fullscreen ? 0 : 16
    // The space the art fits in, across: the view less the frame, or while
    // the details show the space left of their seam less 16 px on each
    // side, during a preview 24 px, so the art never touches their seam
    // (with no gutter, a wide window's art met it). The gutter eases with
    // the details' reveal, as their reserve does; down the view, the frame
    // stays, so the reveal moves the art only across.
    readonly property real artMargin: Math.max(root.artFrame,
        (root.shownPreviewActive ? 24 : 16) * root.infoReveal)
    readonly property real fitLeft: root.artMargin
    readonly property real fitWidth: Math.max(1, albumArtViewport.width - root.infoReserve - 2 * root.artMargin)
    readonly property real fitCenterX: root.fitLeft + root.fitWidth / 2
    readonly property real fitTop: root.artFrame
    readonly property real fitHeight: Math.max(1, albumArtViewport.height - 2 * root.artFrame)
    onFitHeightChanged: root.clampPan()
    onFitWidthChanged: root.clampPan()

    // A button of the preview's: the style's own, as a dialog's
    // button row has, so Apply, the default, is Breeze's default button
    // (a solid accent fill was unlike any other default button), its
    // caption and glyph on the details' type scale (CaptionButton: they
    // were 13 px under 16 px details). The
    // details are dark in both themes, so the buttons take
    // the complementary colours, Breeze's dark set in either. Space
    // presses it rather than playing or pausing, which the viewer's
    // shortcuts would take; keys with modifiers stay the shortcuts'.
    component PreviewButton: Components.CaptionButton {
        property string toolTipText: ""

        Kirigami.Theme.inherit: false
        Kirigami.Theme.colorSet: Kirigami.Theme.Complementary
        focusPolicy: Qt.TabFocus
        font.pointSize: root.infoPointSize
        icon.width: root.detailsIconSize
        icon.height: root.detailsIconSize
        Keys.onShortcutOverride: function(event) {
            event.accepted = KeyUtils.isPlainSpace(event)
        }
        ToolTip.text: toolTipText
        // Not while it is held, as a viewer button's.
        ToolTip.visible: (hovered || visualFocus) && !down && toolTipText.length > 0
        ToolTip.delay: Kirigami.Units.toolTipDelay
    }

    // One of the preview's choice of the two images: the style's radio
    // button, chosen while its image shows, on the details' type scale, in
    // the preview buttons' colours. Pressed, it shows its image. What shows
    // decides it, so a press binds it to that again.
    // Its indicator is drawn in the view's own colours, dark in both
    // themes: a ring at rest, the details' glyph size, and the ring with a
    // filled centre in the text colour when chosen. The style's indicator
    // took the window's palette, so in a light theme the choice that was
    // not on show was a solid white disc on the dark column, brighter than
    // the chosen one. The style's label keeps its focus frame.
    component CompareChoice: RadioButton {
        id: choice

        property bool chosen: false
        property string toolTipText: I18n.i18nc("@info:tooltip", "Left or Right switches between the two images")

        Kirigami.Theme.inherit: false
        Kirigami.Theme.colorSet: Kirigami.Theme.Complementary
        focusPolicy: Qt.TabFocus
        font.pointSize: root.infoPointSize
        autoExclusive: false
        checked: choice.chosen
        spacing: Kirigami.Units.mediumSpacing
        // The ring and the space after it, which the style's label is set
        // off by.
        indicator: Item {
            objectName: "albumArtCompareIndicator"
            x: choice.mirrored ? choice.width - width - choice.rightPadding : choice.leftPadding
            y: choice.topPadding + Math.round((choice.availableHeight - height) / 2)
            implicitWidth: ring.width + choice.spacing
            implicitHeight: ring.height

            Rectangle {
                id: ring
                objectName: "albumArtCompareRing"
                x: choice.mirrored ? parent.width - width : 0
                width: root.detailsIconSize
                height: width
                radius: width / 2
                color: "transparent"
                border.width: 1
                // Brighter under the pointer, whole when chosen.
                border.color: choice.checked || choice.hovered ? root.plot.plotText : root.plot.segmentEdge

                Rectangle {
                    objectName: "albumArtCompareDot"
                    anchors.centerIn: parent
                    width: Math.round(parent.width * 3 / 8)
                    height: width
                    radius: width / 2
                    visible: choice.checked
                    color: root.plot.plotText
                }
            }
        }
        Keys.onShortcutOverride: function(event) {
            event.accepted = KeyUtils.isPlainSpace(event)
        }
        ToolTip.text: choice.toolTipText
        ToolTip.visible: (choice.hovered || choice.visualFocus) && !choice.down
            && choice.toolTipText.length > 0
        ToolTip.delay: Kirigami.Units.toolTipDelay
        onClicked: {
            if (!choice.chosen) {
                root.switchComparisonImage()
            }
            choice.checked = Qt.binding(function() { return choice.chosen })
        }
    }

    FontMetrics {
        id: infoValueMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.infoPointSize
    }

    property real zoom: 1.0
    // One wheel notch zooms by this factor; smaller steps by part of it.
    readonly property real zoomPerNotch: 1.1
    readonly property real wheelPixelsPerNotch: 120
    property real panX: 0.0
    property real panY: 0.0
    property bool pendingInitialView: false

    // Fits the art again: the viewer's Reset, and a double-click.
    function resetView() {
        root.zoom = 1.0
        root.panX = 0.0
        root.panY = 0.0
    }

    // The folder's path with the home folder as "~".
    function displayPath(path) {
        const home = PathUtils.urlToLocalPath(StandardPaths.writableLocation(StandardPaths.HomeLocation))
        if (home.length > 1 && (path === home || path.indexOf(home + "/") === 0)) {
            return "~" + path.substring(home.length)
        }
        return path
    }

    function copyText(text) {
        clipboardText.text = text
        clipboardText.selectAll()
        clipboardText.copy()
        clipboardText.text = ""
    }

    function requestInitialView() {
        root.zoom = 1.0
        root.panX = 0.0
        root.panY = 0.0
        root.pendingInitialView = true
        root.applyInitialView()
    }

    // Opens the context menu from the keyboard, at the viewer's centre.
    function openContextMenu() {
        albumArtViewerContextMenu.popupAt(albumArtViewport,
            albumArtViewport.width / 2, albumArtViewport.height / 2)
    }

    function clampPan() {
        const scaledW = albumArtTransform.width * root.zoom
        const scaledH = albumArtTransform.height * root.zoom
        const limitX = Math.max(0, (scaledW - root.fitWidth) / 2)
        const limitY = Math.max(0, (scaledH - root.fitHeight) / 2)
        root.panX = Math.max(-limitX, Math.min(limitX, root.panX))
        root.panY = Math.max(-limitY, Math.min(limitY, root.panY))
    }

    // Zooms to `nextZoom` keeping the image point at (`x`, `y`) in the
    // viewport under that point, as far as the pan limits allow. The image
    // is centred in the space it fits in, offset by the pan and scaled about
    // its centre, so the point at `pivot = (x, y) - that space's centre`
    // shows the image point `(pivot - pan) / zoom` from the image's centre.
    function zoomAbout(x, y, nextZoom) {
        const pivotX = x - root.fitCenterX
        const pivotY = y - (root.fitTop + root.fitHeight / 2)
        const ratio = nextZoom / root.zoom
        root.zoom = nextZoom
        root.panX = pivotX - (pivotX - root.panX) * ratio
        root.panY = pivotY - (pivotY - root.panY) * ratio
        root.clampPan()
    }

    function isPointOnImage(item, x, y) {
        // Not where the frame hides a zoomed art.
        const inFrame = albumArtFrame.mapFromItem(item, x, y)
        if (inFrame.x < 0 || inFrame.y < 0
                || inFrame.x >= albumArtFrame.width || inFrame.y >= albumArtFrame.height) {
            return false
        }
        const p = albumArtImageFull.mapFromItem(item, x, y)
        const xOff = (albumArtImageFull.width - albumArtImageFull.paintedWidth) / 2
        const yOff = (albumArtImageFull.height - albumArtImageFull.paintedHeight) / 2
        return p.x >= xOff
            && p.y >= yOff
            && p.x <= xOff + albumArtImageFull.paintedWidth
            && p.y <= yOff + albumArtImageFull.paintedHeight
    }

    function applyInitialView() {
        if (!root.pendingInitialView || !root.viewerOpen) {
            return
        }
        if (albumArtViewport.width <= 0 || albumArtViewport.height <= 0) {
            return
        }
        if (albumArtImageFull.status === Image.Loading) {
            return
        }
        root.zoom = 1.0
        root.panX = 0.0
        root.panY = 0.0
        root.clampPan()
        root.pendingInitialView = false
    }

    onInitialViewTokenChanged: root.requestInitialView()
    onViewerOpenChanged: {
        // Opened, the details are at rest from the first frame.
        if (root.viewerOpen) {
            root.moveInfo(false)
        }
        root.applyInitialView()
    }
    onWidthChanged: root.applyInitialView()
    onHeightChanged: root.applyInitialView()

    readonly property string infoPath: (root.fileInfo && root.fileInfo.path) || ""
    readonly property string folderPath: root.sourceKind === "folder" && root.infoPath.length > 0
        ? root.infoPath.substring(0, Math.max(1, root.infoPath.lastIndexOf("/")))
        : ""

    clip: true

    // Black in both themes, as the spectrogram's floor.
    Rectangle {
        objectName: "albumArtFloor"
        anchors.fill: parent
        color: root.plot.plotBg
    }

    // Holds the text Copy Path puts on the clipboard.
    TextEdit {
        id: clipboardText
        visible: false
        textFormat: TextEdit.PlainText
    }

    Item {
        id: albumArtViewport
        objectName: "albumArtViewport"
        anchors.fill: parent
        clip: true
        onWidthChanged: root.applyInitialView()
        onHeightChanged: root.applyInitialView()

        // The space the art fits in, which a zoomed art is cut to, so it
        // never paints into the window's 16 px frame or the gutter beside
        // the details' seam, where the pan stops it.
        Item {
            id: albumArtFrame
            objectName: "albumArtFrame"
            x: root.fitLeft
            y: root.fitTop
            width: root.fitWidth
            height: root.fitHeight
            clip: true

            Item {
                id: albumArtTransform
                // The art's shape: its decoded size's, or the view's until it
                // has loaded. The decode request is a size to fit in, not the
                // art's size, so it says nothing of its shape.
                readonly property real aspect: albumArtImageFull.implicitWidth > 0
                        && albumArtImageFull.implicitHeight > 0
                    ? albumArtImageFull.implicitWidth / albumArtImageFull.implicitHeight
                    : Math.max(1, root.fitWidth) / root.fitHeight

                // Fitted to its space at zoom 1, enlarged if it is smaller.
                width: Math.max(1, Math.min(root.fitWidth, root.fitHeight * aspect))
                height: Math.max(1, width / aspect)
                x: (root.fitWidth - width) / 2 + root.panX
                y: (root.fitHeight - height) / 2 + root.panY
                scale: root.zoom
                transformOrigin: Item.Center

                // Shares its decoded image with albumArtViewerPreloadImage in
                // Main.qml, which must keep the same image options.
                Image {
                    id: albumArtImageFull
                    objectName: "albumArtImage"
                    anchors.fill: parent
                    source: root.viewerSource
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                    asynchronous: true
                    cache: true
                    retainWhileLoading: true
                    sourceSize.width: root.viewerDecodeWidth
                    sourceSize.height: root.viewerDecodeHeight
                    onStatusChanged: root.applyInitialView()
                }
            }
        }

        MouseArea {
            id: albumArtPanArea
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            hoverEnabled: true
            preventStealing: true
            property real lastX: 0
            property real lastY: 0
            cursorShape: root.pointerCursorShape

            onPressed: function(mouse) {
                if (mouse.button === Qt.RightButton) {
                    albumArtViewerContextMenu.popupAt(albumArtPanArea, mouse.x, mouse.y)
                    return
                }
                if (!root.isPointOnImage(albumArtPanArea, mouse.x, mouse.y)) {
                    root.closeViewer()
                    return
                }
                lastX = mouse.x
                lastY = mouse.y
            }

            onPositionChanged: function(mouse) {
                if (!pressed || root.zoom <= 1.0) {
                    return
                }
                root.panX += mouse.x - lastX
                root.panY += mouse.y - lastY
                lastX = mouse.x
                lastY = mouse.y
                root.clampPan()
            }

            onDoubleClicked: function(mouse) {
                if (mouse.button !== Qt.LeftButton) {
                    return
                }
                if (root.zoom > 1.0) {
                    root.resetView()
                } else {
                    root.zoomAbout(mouse.x, mouse.y, 2.0)
                }
            }

            onWheel: function(wheel) {
                const notches = WheelUtils.verticalNotches(wheel, root.wheelPixelsPerNotch)
                if (notches === 0) {
                    wheel.accepted = false
                    return
                }
                const oldZoom = root.zoom
                let nextZoom = Math.max(1.0, Math.min(
                    6.0, oldZoom * Math.pow(root.zoomPerNotch, notches)))
                // Rounding leaves zooming in and back out a hair above the
                // fitted size; land on it, so the view is fitted again.
                if (nextZoom - 1.0 < 0.0001) {
                    nextZoom = 1.0
                }
                if (nextZoom === oldZoom) {
                    wheel.accepted = true
                    return
                }
                root.zoomAbout(wheel.x, wheel.y, nextZoom)
                wheel.accepted = true
            }
        }

        Components.AppMenu {
            id: albumArtViewerContextMenu
            objectName: "albumArtViewerContextMenu"
            // An item in the viewer's window, not a window of its own. The
            // viewer moves between its full-screen window and the main
            // window, and Qt keeps a popup's window on the window it first
            // opened over, so after the move the menu opened in a window
            // that never showed. Over the full-screen viewer the menu has
            // the whole screen anyway.
            popupType: Popup.Item

            Components.AppMenuItem { action: root.replaceFromItunesAction }
            Components.AppMenuItem {
                enabled: false
                visible: !root.replaceFromItunesAction.enabled
                text: root.currentTrackItunesArtworkDisabledReason()
            }
        }
    }

    // A file it cannot read: the view's own state, in place of the art.
    Column {
        objectName: "albumArtErrorState"
        anchors.centerIn: albumArtViewport
        width: Math.min(implicitWidth, albumArtViewport.width - 24)
        spacing: 6
        visible: albumArtImageFull.status === Image.Error

        Kirigami.Icon {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 16
            height: 16
            source: "image-missing"
            isMask: true
            color: root.plot.plotTextSecondary
        }

        Label {
            objectName: "albumArtErrorText"
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(implicitWidth, parent.width)
            textFormat: Text.PlainText
            text: I18n.i18nc("@info", "Couldn't load this image.")
            color: root.plot.plotTextSecondary
            elide: Text.ElideMiddle
        }
    }

    Rectangle {
        objectName: "albumArtInfoSeam"
        visible: infoColumn.visible
        opacity: root.infoBackingLevel
        x: infoColumn.x - 1
        width: 1
        height: parent.height
        // The one seam colour, solid, over any art: as the preview's rule and
        // the strip's rule, which it meets, the plates' edge on the details'
        // strip colour (on the floor's black it was #242424 between their
        // #333333, and nearly went against the black).
        color: Qt.tint(root.plot.plotStrip, root.plot.plotPlateEdge)
    }

    // The details: the file's name, then label and value rows; then the
    // folder's label with Copy Path on its line, and the path under them
    // across the column. The rows' labels share a column
    // as wide as the widest of them, up to two fifths of the row, so every
    // value starts at the same x and keeps the rest; a label wider than that
    // wraps between its words, and the column is never narrower than its
    // widest word.
    // The column is about 40 characters wide, 280 px with its seam at the
    // default font, up to two fifths of the view, and never under 280 px;
    // in a wide view, a quarter of it, up to 320 px, a seventh wider, so the
    // details are not crammed beside a wide art (as at 280 px in a 1600 px
    // window). Over the whole screen it follows its text, 1.2 times larger:
    // 336 px, or as wide as what it holds whole wants, its widest row and
    // the path's longest folder, up to two fifths of the screen (at 320 px
    // a folder's path was cut beside the screen's room to spare; at 40
    // characters of a large font, it stood empty beside a smaller art).
    // Either way it takes no more of the art's room than it needs: no more
    // than a square art at the view's height leaves beside it, unless what
    // it holds whole, with a file size's exact count under its rounded
    // size, needs more.
    // During a preview, and over the whole screen whether a preview or
    // not, it is as wide as a candidate's two buttons side by side want
    // if two fifths of the view or its own width hold them; otherwise they
    // stack, as a longer translation's do, and in a window it is up to half
    // the view, and wider still, up to three quarters, where one of them
    // alone needs more, as on a small screen with a large font, so neither
    // is cut short.
    Item {
        id: infoColumn
        objectName: "albumArtInfoColumn"
        readonly property real widthScale: root.fullscreen
            ? root.infoScale : Math.max(280, Math.min(320, Math.floor(root.width / 4))) / 280
        // Without its seam: 279 px, 319 px in a view 1280 px wide or more,
        // 335 px over the whole screen.
        readonly property real minimumWidth: Math.round(280 * infoColumn.widthScale) - 1
        // Forty characters of the details' text, in a window, and a quarter
        // of the view's width wider in a wide one, as the column.
        readonly property real fortyCharacters: Math.max(infoColumn.minimumWidth,
            Math.ceil(infoFontMetrics.averageCharacterWidth * 40 * infoColumn.widthScale) - 1)
        // What the details hold whole, with the padding: the widest row's
        // label and value on one line and the path's longest folder with its
        // slash (where the path breaks). The column over the whole screen is
        // as wide, so it is never wider than its text, nor cuts the path;
        // during a comparison it keeps one width for both images instead.
        readonly property real contentWidth: Math.ceil(Math.max(infoRows.widestRow,
            folderPathLabel.longestName)) + 2 * root.infoPadding
        // The least they hold whole: the same with a file size's exact
        // count under its rounded size.
        readonly property real leastContentWidth: Math.ceil(Math.max(infoRows.narrowestRow,
            folderPathLabel.longestName)) + 2 * root.infoPadding
        // What a square art at the view's full height, inside the window's
        // frame, leaves beside it, with its 16 px gutters and the seam: the details take no more of the
        // art's room than they must hold whole (at 24 pt, they kept the file
        // size's exact count on its line, and the art was some 120 px
        // smaller over the whole screen and 70 px in a window). From the
        // view alone, not the art's shape, which is known only once it has
        // loaded, so the column never moves as it does.
        readonly property real besideArt: Math.max(0,
            Math.floor(root.width - (root.height - 2 * root.artFrame) - 2 * 16 - 1))
        visible: root.infoBackingLevel > 0
        // At the view's right edge, where it rests, while it fades in or
        // out.
        x: root.width - infoColumn.width
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        // The buttons by the preview's state, not their visibility: hidden
        // with the text until it fades in, they would widen the column
        // only once its slide had ended, and the backing and art jumped.
        readonly property real widestButton: Math.ceil(Math.max(previewBackButton.implicitWidth,
            root.shownPreviewHasCandidate ? previewApplyButton.implicitWidth : 0,
            root.shownComparisonModeAvailable
                ? Math.max(compareCurrentChoice.implicitWidth, compareItunesChoice.implicitWidth) : 0))
            + 2 * root.infoPadding
        // A candidate's preview's two buttons side by side, with the
        // padding: what its column is as wide as, in a wide view.
        readonly property real buttonsSideBySide: Math.ceil(previewBackButton.implicitWidth
            + previewButtons.spacing + previewApplyButton.implicitWidth) + 2 * root.infoPadding
        // Over the whole screen, every column is as wide as a candidate's
        // preview's, so the art rests at the same x in each (the details'
        // was 22 px narrower than the preview's, and the art sat 12 px
        // further right in one than in the other).
        readonly property real buttonsRow: !root.shownPreviewHasCandidate && !root.fullscreen ? 0
            : infoColumn.buttonsSideBySide
        // The details' own width, outside a comparison: as wide as what
        // they hold whole, or as the room beside the art if that is more,
        // up to their width on one line (forty characters in a window), and
        // up to two fifths of the view.
        readonly property real detailsWidth: Math.min(Math.floor(root.width * 0.4),
            root.fullscreen ? Math.max(infoColumn.leastContentWidth,
                                       Math.min(infoColumn.contentWidth, infoColumn.besideArt))
                            : Math.min(infoColumn.fortyCharacters,
                                       Math.max(infoColumn.leastContentWidth, infoColumn.besideArt)))
        // Its width settles before it shows and changes at once, with no
        // animation, as the font or the details change.
        width: root.shownPreviewActive || root.fullscreen
            ? Math.max(infoColumn.minimumWidth,
                // Comparing, not the text of the image on show: the current
                // art's folder widened the column, and the comparison's
                // button moved from under the pointer with its edge.
                root.fullscreen ? (root.shownPreviewActive && root.shownComparisonModeAvailable ? 0
                                   : infoColumn.detailsWidth)
                                : Math.min(Math.floor(root.width / 2), infoColumn.fortyCharacters),
                infoColumn.buttonsRow <= Math.floor(root.width * 0.4) ? infoColumn.buttonsRow : 0,
                root.shownPreviewActive ? Math.min(Math.floor(root.width * 0.75), infoColumn.widestButton) : 0)
            : Math.max(infoColumn.minimumWidth, infoColumn.detailsWidth)

        // The details' text: the body font, 1.2 times it over the whole
        // screen.
        FontMetrics {
            id: infoFontMetrics
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.infoPointSize
        }

        // Opaque once shown, so the details read the same over any art:
        // the plot's strip colour, as the title strip's over the whole
        // screen.
        Rectangle {
            objectName: "albumArtInfoBacking"
            anchors.fill: parent
            opacity: root.infoBackingLevel
            color: root.plot.plotStrip
        }

        // Presses, the wheel and the pointer's hover on the details and
        // their seam stay on them, off the art's pan and zoom below.
        MouseArea {
            objectName: "albumArtInfoInputArea"
            anchors.fill: parent
            anchors.leftMargin: -1
            acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
            hoverEnabled: true
            cursorShape: Qt.ArrowCursor
            onPressed: root.focusFullscreen()
            onWheel: function(wheel) { wheel.accepted = true }
        }

        // Nothing of the details shows past the backing.
        Item {
            objectName: "albumArtInfoClip"
            anchors.fill: parent
            clip: true

            // The details' text and buttons, where they rest: they fade in
            // once the backing is nearly there under them, and out before
            // it goes.
            Item {
                id: infoContent
                objectName: "albumArtInfoContent"
                width: infoColumn.width
                height: infoColumn.height
                opacity: root.infoTextLevel
                visible: opacity > 0

                // The details, cut short at the column's foot if a large font
                // in a small view makes them taller than the room they have.
                Item {
                    id: infoBody
                    objectName: "albumArtInfoBody"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    clip: true

                    ColumnLayout {
                        id: infoLayout
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.leftMargin: root.infoPadding
                        anchors.rightMargin: root.infoPadding
                        anchors.topMargin: root.uiPalette.scaledSize(12) + root.infoTopInset
                        spacing: 0

                        // During a preview, which image shows, such as "iTunes
                        // Artwork", is the heading, and its file's name is a row
                        // of the details (the two images' files are often both
                        // "cover.jpg", which headed the details of either).
                        // Comparing the two, "Artwork Preview" heads the choice
                        // of the two under it, whose chosen one names the image:
                        // the heading stays the same, so the choice never moves
                        // (an image's name over it, a translation that wrapped
                        // for one name and not the other would move it). A
                        // longer translation wraps.
                        Label {
                            id: previewHeading
                            objectName: "albumArtPreviewLabel"
                            Layout.fillWidth: true
                            // 8 px over the choice, which is the heading's own,
                            // 12 px over the buttons, more over the whole screen.
                            Layout.bottomMargin: Math.round((root.comparing ? 8 : 12) * root.infoScale)
                            visible: root.headedByImage
                            textFormat: Text.PlainText
                            text: root.comparing
                                ? I18n.i18nc("@title the viewer compares the current album art with artwork found on iTunes",
                                             "Artwork Preview")
                                : root.shownPreviewLabel
                            font.pointSize: root.infoTitlePointSize
                            font.weight: Font.DemiBold
                            color: root.plot.plotText
                            wrapMode: Text.WordWrap
                        }

                        // Which image shows: the current art or the iTunes artwork,
                        // as a choice of two under the heading, with the details
                        // it switches between (at the column's foot, beside Apply, it
                        // was some 1,000 px below them over the whole screen), the one
                        // on show chosen, as Left and Right choose them, its words
                        // and its state the same (a button that named the other
                        // image, drawn checked, said the opposite of its caption).
                        // Neither moves nor changes as the image changes, the
                        // choice alone does: nothing above it changes with the
                        // image. Side by side on the details' text edge; stacked
                        // where they do not fit, as far apart as the buttons. 12 px
                        // over the buttons that act on it, more over the whole
                        // screen.
                        Item {
                            id: compareSwitch
                            objectName: "albumArtCompareSwitch"
                            readonly property real choiceGap: root.uiPalette.scaledSize(2 * Kirigami.Units.largeSpacing)
                            // The text's width in the column, from the layout's
                            // anchors: the layout's width for the switch, which
                            // its choices' widths fed back into, looped.
                            readonly property real availableWidth: infoLayout.width
                            readonly property bool oneRow: compareCurrentChoice.implicitWidth + compareSwitch.choiceGap
                                + compareItunesChoice.implicitWidth <= compareSwitch.availableWidth
                            visible: root.comparing
                            Layout.preferredWidth: compareSwitch.availableWidth
                            Layout.bottomMargin: Math.round(12 * root.infoScale)
                            implicitHeight: compareSwitch.oneRow
                                ? Math.max(compareCurrentChoice.height, compareItunesChoice.height)
                                : compareCurrentChoice.height + previewButtons.spacing + compareItunesChoice.height
                            Accessible.role: Accessible.Grouping
                            Accessible.name: previewHeading.text

                            CompareChoice {
                                id: compareCurrentChoice
                                objectName: "albumArtCompareCurrentChoice"
                                width: Math.min(implicitWidth, compareSwitch.availableWidth)
                                chosen: root.sourceKind !== "itunes"
                                text: I18n.i18nc("@option:radio the album's art as it is now", "Current Album Art")
                            }

                            CompareChoice {
                                id: compareItunesChoice
                                objectName: "albumArtCompareItunesChoice"
                                x: compareSwitch.oneRow ? compareCurrentChoice.implicitWidth + compareSwitch.choiceGap : 0
                                y: compareSwitch.oneRow ? 0 : compareCurrentChoice.height + previewButtons.spacing
                                width: Math.min(implicitWidth, compareSwitch.availableWidth)
                                chosen: root.sourceKind === "itunes"
                                text: I18n.i18nc("@option:radio artwork found on iTunes", "iTunes Artwork")
                            }
                        }

                        // The preview's buttons, as a dialog's button row, under
                        // the choice they act on (at the column's foot, over the
                        // whole screen, some 1,100 px of empty column parted them
                        // from it), or under the heading where there is no
                        // choice: at the end of a row, the default one, Apply
                        // iTunes Artwork, last, 8 px apart (6 px read pinched),
                        // more over the whole screen. When they do not fit side
                        // by side, with a larger font or a longer translation,
                        // they stack, each the text's width, Back to Results
                        // first. Nothing above them changes with the image on
                        // show, so they never move from under the pointer as it
                        // changes. Bindings place them in the row, so they are
                        // in place the moment Apply shows or hides: a layout
                        // would place them only at its next polish, leaving
                        // Apply where it was laid out before, past the column's
                        // end, until then.
                        Item {
                            id: previewButtons
                            objectName: "albumArtPreviewButtons"
                            readonly property real spacing: Math.round(Kirigami.Units.largeSpacing * root.infoScale)
                            // The text's width, from the layout's anchors, which
                            // is the row's at once: the row's own width is the
                            // layout's to set at its next polish.
                            readonly property real rowWidth: infoLayout.width
                            // Side by side, the two share what the row has beyond
                            // their own widths, so the row spans the text's width.
                            readonly property real share: previewApplyButton.visible
                                ? Math.max(0, (rowWidth - previewBackButton.implicitWidth - spacing
                                               - previewApplyButton.implicitWidth) / 2)
                                : 0
                            readonly property bool oneRow: previewBackButton.implicitWidth
                                + (previewApplyButton.visible
                                    ? spacing + previewApplyButton.implicitWidth : 0) <= rowWidth
                            visible: root.shownPreviewActive
                            Layout.fillWidth: true
                            implicitHeight: oneRow
                                ? Math.max(previewBackButton.height,
                                    previewApplyButton.visible ? previewApplyButton.height : 0)
                                : previewBackButton.height + (previewApplyButton.visible
                                    ? spacing + previewApplyButton.height : 0)

                            PreviewButton {
                                id: previewBackButton
                                objectName: "albumArtPreviewBackButton"
                                x: previewButtons.oneRow
                                    ? (previewApplyButton.visible
                                        ? previewApplyButton.x - previewButtons.spacing
                                        : previewButtons.rowWidth) - width
                                    : 0
                                y: previewButtons.oneRow ? (previewButtons.implicitHeight - height) / 2 : 0
                                width: previewButtons.oneRow ? Math.floor(implicitWidth + previewButtons.share)
                                                             : previewButtons.rowWidth
                                icon.name: "go-previous"
                                text: I18n.i18nc("@action:button", "Back to Results")
                                toolTipText: I18n.i18nc("@info:tooltip %1 is the key", "Back to Results (%1)", "Esc")
                                onClicked: root.closeViewer()
                            }

                            PreviewButton {
                                id: previewApplyButton
                                objectName: "albumArtPreviewApplyButton"
                                x: previewButtons.oneRow ? previewButtons.rowWidth - width : 0
                                y: previewButtons.oneRow
                                    ? (previewButtons.implicitHeight - height) / 2
                                    : previewBackButton.height + previewButtons.spacing
                                width: previewButtons.oneRow ? Math.ceil(implicitWidth + previewButtons.share)
                                                             : previewButtons.rowWidth
                                visible: root.shownPreviewHasCandidate
                                enabled: root.shownPreviewCanApply
                                // Breeze draws the button marked default as such.
                                Accessible.defaultButton: true
                                icon.name: "dialog-ok-apply"
                                // Named, as it applies that artwork also while the
                                // current art shows to compare ("Apply" read as applying
                                // the image on show).
                                text: I18n.i18nc("@action:button artwork found on iTunes; keep it short",
                                                 "Apply iTunes Artwork")
                                toolTipText: I18n.i18nc("@info:tooltip",
                                                        "Replace the album art with the iTunes artwork")
                                onClicked: root.applyPreview()
                            }
                        }

                        // A quiet 1 px rule, in the details' seam colour, sets the
                        // decision, the choice and its buttons, apart from the
                        // image's details under it, 16 px clear of each, more over
                        // the whole screen (at 12 px and no rule, the choice read
                        // as pressed into the rows).
                        Rectangle {
                            objectName: "albumArtPreviewRule"
                            visible: root.shownPreviewActive
                            Layout.fillWidth: true
                            Layout.topMargin: Math.round(16 * root.infoScale)
                            Layout.bottomMargin: Math.round(16 * root.infoScale) - root.infoRowTopMargin
                            implicitHeight: 1
                            color: Qt.tint(root.plot.plotStrip, root.plot.plotPlateEdge)
                        }

                        // The labels' column: as wide as the widest label, and 80 px
                        // or more at the default font (76 px, the width of
                        // "Dimensions", was too tight); never so wide that it leaves
                        // the values under 60% of the row, or narrower than a
                        // label's widest word.
                        readonly property real labelColumnWidth: Math.max(
                            Math.ceil(infoRows.widestWord),
                            Math.min(Math.max(Math.ceil(infoRows.widestLabel),
                                              root.infoLabelColumnMinimum),
                                     Math.floor(infoLayout.width * 0.4)))

                        // The file's name, or "Embedded Image", heads the details
                        // outside a preview, 12 px clear of the rows, more over the
                        // whole screen (at 8 px it ran into them). During a preview,
                        // which image shows heads them, and the current art's file
                        // name is a row after Source ("File name"): under the
                        // heading, it came and went with the image shown and moved
                        // the rows the two images share by some 22 px at each
                        // switch. An iTunes candidate has no file of its own until
                        // it is applied, so it has no such row: the name it would
                        // be saved under read as the current art's.
                        readonly property string fileName: (root.fileInfo && root.fileInfo.fileName)
                            || PathUtils.pathFromAnyUrl(root.viewerSource).replace(/^.*\//, "")
                        Label {
                            id: albumArtInfoTitle
                            objectName: "albumArtInfoTitle"
                            Layout.fillWidth: true
                            visible: !root.headedByImage
                            Layout.bottomMargin: Math.round(12 * root.infoScale)
                            textFormat: Text.PlainText
                            text: root.sourceKind === "embedded"
                                ? I18n.i18nc("@info:title album art stored in the track's file", "Embedded Image")
                                : infoLayout.fileName
                            font.pointSize: root.infoTitlePointSize
                            font.weight: Font.DemiBold
                            color: root.plot.plotText
                            elide: Text.ElideMiddle
                        }

                        Repeater {
                            id: infoRows
                            // Of every row, shown or not, so the values stay where they
                            // are when a row hides for another image.
                            readonly property real widestLabel: {
                                let widest = 0
                                for (let i = 0; i < infoRows.count; ++i) {
                                    const row = infoRows.itemAt(i)
                                    if (row) {
                                        widest = Math.max(widest, row.labelImplicitWidth)
                                    }
                                }
                                return widest
                            }
                            // The widest row on one line: the labels' column, as
                            // wide as its widest label, and the widest value (of
                            // the rows the image has, whether the column shows or
                            // not, so it is as wide as it rests while it slides).
                            readonly property real widestRow: infoRows.rowFor(false)
                            // The same with a file size's exact count under its
                            // rounded size, where the row breaks it.
                            readonly property real narrowestRow: infoRows.rowFor(true)
                            // The values by their text's width, not the labels'
                            // implicit widths: a value's text follows its width.
                            function rowFor(broken) {
                                let value = 0
                                for (let i = 0; i < infoRows.count; ++i) {
                                    const row = infoRows.itemAt(i)
                                    if (row && row.modelData.value.length > 0) {
                                        value = Math.max(value, broken ? row.valueBrokenWidth : row.valueWholeWidth)
                                    }
                                }
                                return value <= 0 ? 0
                                    : Math.max(Math.ceil(infoRows.widestWord), Math.ceil(infoRows.widestLabel),
                                               root.infoLabelColumnMinimum) + infoRows.rowSpacing + value
                            }
                            readonly property real rowSpacing: 12
                            // The widest single word of any label: a label wraps only
                            // between its words.
                            readonly property real widestWord: {
                                let widest = 0
                                for (let i = 0; i < infoRows.count; ++i) {
                                    const row = infoRows.itemAt(i)
                                    if (row) {
                                        widest = Math.max(widest, row.labelWidestWord)
                                    }
                                }
                                return widest
                            }
                            // During a comparison, the rows the two images share keep
                            // their lines while an image's details are not known yet,
                            // empty (they arrive from a worker: hidden until then,
                            // the rows under them moved up, and down again).
                            model: [
                                { name: I18n.i18nc("@label image width and height", "Dimensions"),
                                  keepsLine: true,
                                  value: root.fileInfo && root.fileInfo.width > 0 && root.fileInfo.height > 0
                                      ? I18n.i18nc("@info image size, width × height", "%1 × %2 px",
                                          Number(root.fileInfo.width).toLocaleString(Qt.locale(), "f", 0),
                                          Number(root.fileInfo.height).toLocaleString(Qt.locale(), "f", 0))
                                      : "" },
                                { name: I18n.i18nc("@label", "File size"),
                                  keepsLine: true,
                                  parts: root.fileSizeParts(root.fileInfo),
                                  value: (root.fileInfo && root.fileInfo.fileSizeText) || "" },
                                { name: I18n.i18nc("@label image file format", "Format"),
                                  keepsLine: true,
                                  value: (root.fileInfo && (root.fileInfo.format || root.fileInfo.extension)) || "" },
                                { name: I18n.i18nc("@label where the album art is from", "Source"),
                                  value: root.sourceKind === "embedded"
                                      ? I18n.i18nc("@info album art source", "Embedded in the track")
                                      : (root.sourceKind === "itunes"
                                          ? I18n.i18nc("@info album art source", "iTunes")
                                          : I18n.i18nc("@info album art source", "Folder image")) },
                                { name: I18n.i18nc("@label the name of the image's file", "File name"),
                                  value: root.headedByImage && root.sourceKind === "folder" ? infoLayout.fileName : "" }
                            ]

                            delegate: RowLayout {
                                required property var modelData
                                readonly property real labelImplicitWidth: infoLabel.implicitWidth
                                // A file size's two parts, its rounded size and the
                                // exact count after it (root.fileSizeParts); any
                                // other value is one part.
                                readonly property var valueParts: modelData.parts && modelData.parts.length === 2
                                    ? modelData.parts : [modelData.value]
                                readonly property real valueWholeWidth: Math.ceil(valueMetrics.advanceWidth(modelData.value))
                                // Its widest part, as wide as the value is with the
                                // count on a line of its own.
                                readonly property real valueBrokenWidth: {
                                    let widest = 0
                                    for (const part of valueParts) {
                                        widest = Math.max(widest, valueMetrics.advanceWidth(part))
                                    }
                                    return Math.ceil(widest)
                                }
                                readonly property real labelWidestWord: {
                                    let widest = 0
                                    for (const word of infoLabel.text.split(/\s+/)) {
                                        widest = Math.max(widest, labelMetrics.advanceWidth(word))
                                    }
                                    return widest
                                }
                                objectName: "albumArtInfoRow"
                                Layout.fillWidth: true
                                // A row's height: a line of the value and the inset
                                // above and below it; more if the value or the label
                                // wraps. The label stands on the value's baseline.
                                Layout.topMargin: root.infoRowTopMargin
                                Layout.bottomMargin: root.infoRowBottomMargin
                                // The value's lines, or the label's, standing on the
                                // value's baseline, if they reach further down;
                                // whole pixels, so the rows keep their rhythm.
                                Layout.preferredHeight: Math.round(Math.max(infoValue.implicitHeight,
                                    infoLabel.implicitHeight + infoValue.baselineOffset - infoLabel.baselineOffset))
                                visible: modelData.value.length > 0
                                    || (root.headedByImage && modelData.keepsLine === true)
                                spacing: infoRows.rowSpacing

                                Label {
                                    id: infoLabel
                                    objectName: "albumArtInfoLabel"
                                    // Exactly the column's width, however long the value.
                                    Layout.minimumWidth: infoLayout.labelColumnWidth
                                    Layout.preferredWidth: infoLayout.labelColumnWidth
                                    Layout.maximumWidth: infoLayout.labelColumnWidth
                                    Layout.alignment: Qt.AlignBaseline
                                    textFormat: Text.PlainText
                                    text: modelData.name
                                    // A line kept for a value not known yet is empty.
                                    opacity: modelData.value.length > 0 ? 1 : 0
                                    font.pointSize: root.infoLabelPointSize
                                    color: root.plot.plotTextSecondary
                                    wrapMode: Text.WordWrap

                                    FontMetrics {
                                        id: labelMetrics
                                        font: infoLabel.font
                                    }
                                }

                                // Where the row cannot hold a file size on one
                                // line, its exact count goes on a line of its
                                // own under the rounded size, whole and in the
                                // labels' secondary ink, as a detail of it
                                // (wrapped as words, it broke inside the
                                // brackets, "(251,762" over "bytes)"; under it
                                // in brackets and the value's ink, it read as a
                                // second value), so the column need not widen
                                // for it.
                                Label {
                                    id: infoValue
                                    objectName: "albumArtInfoValue"
                                    readonly property bool broken: valueParts.length > 1
                                        && valueWholeWidth > infoValue.width + 0.5
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignBaseline
                                    textFormat: Text.PlainText
                                    text: infoValue.broken ? valueParts[0] : modelData.value
                                    // Room under its line for the count's.
                                    bottomPadding: infoValue.broken ? Math.ceil(exactCount.implicitHeight) : 0
                                    font.pointSize: root.infoPointSize
                                    font.features: root.uiPalette.tabularFigures
                                    color: root.plot.plotText
                                    wrapMode: Text.Wrap

                                    FontMetrics {
                                        id: valueMetrics
                                        font: infoValue.font
                                    }

                                    Label {
                                        id: exactCount
                                        objectName: "albumArtInfoValueDetail"
                                        visible: infoValue.broken
                                        x: infoValue.leftPadding
                                        y: infoValue.topPadding + Math.ceil(infoValue.contentHeight)
                                        width: Math.max(0, infoValue.width - infoValue.leftPadding
                                                               - infoValue.rightPadding)
                                        textFormat: Text.PlainText
                                        text: valueParts.length > 1 ? valueParts[1] : ""
                                        font: infoValue.font
                                        color: root.plot.plotTextSecondary
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }
                        }

                        // The folder: its label with Copy Path on a line of their
                        // own, and under them the path across the column's whole
                        // width (in the grid, the path had the values' part of
                        // the row and broke onto a second line; with Copy Path at
                        // its first line's end, the button floated away from what
                        // it copies). A long path wraps after a slash, on the lines
                        // it needs up to eight, and what does not fit is elided (on
                        // three lines, a large font cut a typical path short over
                        // an empty column). During a preview, under the candidate's
                        // label and Apply, it takes up to three.
                        ColumnLayout {
                            id: folderRow
                            objectName: "albumArtFolderRow"
                            visible: root.folderPath.length > 0
                            Layout.fillWidth: true
                            Layout.topMargin: root.infoRowTopMargin
                            Layout.bottomMargin: root.infoRowBottomMargin
                            // The label and the path 4 px apart, a step more over
                            // the whole screen, as the text is (centred on the
                            // label's line, the button set the gap, and over the
                            // whole screen the path stood further from its label
                            // than in a window); more only where the button, or
                            // its keyboard focus ring 3 px outside it, would reach
                            // into the path (its box and ring met the path's
                            // first line).
                            spacing: Math.max(Math.round(Kirigami.Units.smallSpacing * root.infoScale),
                                Math.ceil(copyPathButton.y + copyPathButton.implicitHeight
                                          + copyPathButton.focusRingOutset - folderHead.implicitHeight))

                            // The label, and Copy Path on its line, on one axis
                            // with the viewer's Close above, so that the column has
                            // one line of buttons at its edge. The button reaches
                            // out into the column's padding there; it is Close's
                            // size, its target, and its glyph the details' own,
                            // a step larger over the whole screen (Close's, the
                            // title strip's 22 px there, stood half again as tall
                            // as the label's letters and hung below them; at
                            // 16 px beside the larger text, it read as a stray
                            // mark). The glyph is centred on the label's capitals,
                            // where the eye finds the word's middle, rather than on
                            // its line, whose descent below the letters drew it
                            // low. Its glyph is in Close's ink and it has Close's
                            // hover, so the two read as one column of buttons (in
                            // the labels' secondary ink, it read fainter and
                            // smaller than Close above it).
                            Item {
                                id: folderHead
                                objectName: "albumArtFolderHead"
                                Layout.fillWidth: true
                                implicitHeight: Math.ceil(folderLabel.implicitHeight)

                                // The label's capitals, measured on a capital H:
                                // their middle over the line's top.
                                TextMetrics {
                                    id: folderCapitals
                                    font: folderLabel.font
                                    text: "H"
                                }
                                readonly property real capitalsMiddle: folderLabel.baselineOffset
                                    + folderCapitals.tightBoundingRect.y + folderCapitals.tightBoundingRect.height / 2

                                Label {
                                    id: folderLabel
                                    objectName: "albumArtFolderLabel"
                                    width: Math.min(implicitWidth, Math.max(0, copyPathButton.x - Kirigami.Units.smallSpacing))
                                    height: folderHead.height
                                    textFormat: Text.PlainText
                                    text: I18n.i18nc("@label the folder the image is in", "Folder")
                                    font.pointSize: root.infoLabelPointSize
                                    color: root.plot.plotTextSecondary
                                    elide: Text.ElideRight
                                }

                                Components.ViewerToolButton {
                                    id: copyPathButton
                                    objectName: "albumArtCopyPathButton"
                                    x: root.controlsAxisInset < 0 ? folderHead.width - width
                                        : Math.round(folderHead.width + root.infoPadding - root.controlsAxisInset - width / 2)
                                    // The glyph's middle, where the button puts it,
                                    // on the capitals' middle, rounded up.
                                    y: Math.floor(folderHead.capitalsMiddle - Math.round((height - icon.height) / 2)
                                                  - icon.height / 2)
                                    implicitWidth: root.controlsButtonSize
                                    implicitHeight: root.controlsButtonSize
                                    icon.width: root.detailsIconSize
                                    icon.height: root.detailsIconSize
                                    uiPalette: root.uiPalette
                                    plotColors: root.plot
                                    // A faint edge at rest, kin to the plates',
                                    // so it reads as a button among the details'
                                    // text (bare, it read as a stray glyph).
                                    restingEdge: true
                                    text: I18n.i18nc("@action:button", "Copy Path")
                                    icon.name: "edit-copy"
                                    Accessible.description: root.folderPath
                                    onClicked: root.copyText(root.folderPath)
                                }
                            }

                            // The path is sized by the row rather than by the
                            // layout: its text follows its width, which a layout
                            // would take from the text.
                            Item {
                                id: folderPathRow
                                objectName: "albumArtFolderPathRow"
                                Layout.fillWidth: true
                                implicitHeight: folderPathLabel.implicitHeight

                                Label {
                                    id: folderPathLabel
                                    objectName: "albumArtFolderPath"
                                    // The path as shown whole, and whether it is cut
                                    // short.
                                    readonly property string path: root.displayPath(root.folderPath)
                                    readonly property bool elided: folderPathLabel.truncated
                                    // Its longest folder with its slash, which a
                                    // line holds whole where it is as wide.
                                    readonly property real longestName: {
                                        let widest = 0
                                        for (const name of folderPathLabel.path.split("/")) {
                                            widest = Math.max(widest, folderPathMetrics.advanceWidth(name + "/"))
                                        }
                                        return widest
                                    }
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    // The lines break only between folders, never
                                    // inside a folder's name that fits on a line.
                                    // The tooltip, Copy Path and the accessible name
                                    // keep the path as it is.
                                    text: BreakableText.breakablePath(folderPathLabel.path, function(name) {
                                        return folderPathMetrics.advanceWidth(name) <= folderPathLabel.width
                                    })
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    elide: Text.ElideRight
                                    maximumLineCount: root.shownPreviewActive ? 3 : 8
                                    font.pointSize: root.infoPointSize
                                    color: root.plot.plotText
                                    Accessible.name: folderPathLabel.path

                                    HoverHandler {
                                        id: folderPathHover
                                    }

                                    // The whole path, however it is elided, as
                                    // it is, in the details' dark colours in a
                                    // light theme too, as the viewer's buttons'
                                    // tooltips are (the style's light tooltip
                                    // flashed over the dark column).
                                    Components.PlainToolTip {
                                        objectName: "albumArtFolderPathToolTip"
                                        message: root.folderPath
                                        visible: folderPathHover.hovered && root.folderPath.length > 0
                                        delay: Kirigami.Units.toolTipDelay
                                        Kirigami.Theme.colorSet: Kirigami.Theme.Complementary
                                    }

                                    FontMetrics {
                                        id: folderPathMetrics
                                        font: folderPathLabel.font
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
