// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import FerrousUi 1.0
import org.kde.kirigami 2.20 as Kirigami
import "../logic/ChannelLabels.js" as ChannelLabels
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/PlotLanes.js" as PlotLanes

Item {
    id: root

    required property var uiBridge
    required property var uiPalette
    // Where playback is; see PlaybackClock.
    property var clock: null
    property var seekCommitted: null
    property bool interactiveOverlaysVisible: true
    // The overlays as they fade with the viewer's controls, from 1 to 0:
    // the crosshair shows until they have faded out. Without a level of
    // the viewer's, they show and hide at once.
    property real interactiveOverlaysLevel: root.interactiveOverlaysVisible ? 1 : 0
    // How much of the crosshair shows besides that: none while the pointer
    // is on a plate of the plot (PlotLayer's crosshairLevel).
    property real crosshairLevel: 1
    // How much of it its horizontal line and level show (the item's
    // crosshairValueOpacity): none while a middle-drag pans, whose still
    // pointer has the levels churn through them; the time's line and
    // plate stay (#766). Fading over shortDuration, OutCubic, as the
    // crosshair does (PlotLayer's crosshairLevel); at once with animations
    // off.
    property real crosshairValueLevel: root.panning ? 0 : 1
    Behavior on crosshairValueLevel {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    // Whether the plot draws the playhead; see Main.qml's mode switch.
    property bool playheadVisible: true
    // Whether a viewer shows it, where its lanes' seam is the viewer's.
    property bool viewerMode: false
    property var pointerActivity: null
    property size reservedCorner: Qt.size(0, 0)
    // What the lowest lane's label and buttons take of it; see PlotLayer.
    property rect laneHeadBounds: Qt.rect(0, 0, 0, 0)
    // The plot's width: the level meter's column takes the rest.
    property real plotWidth: root.width
    // How much larger than the window's the crosshair's readout is: as the
    // lane heads' (PlotLayer.textScale).
    property real textScale: 1
    // A time of the track to follow, such as where its file is cut off, or
    // -1; markerX is where the plot draws it, NaN while it does not.
    property real markerSeconds: -1
    readonly property real markerX: waveform.markerX
    readonly property alias waveformItem: waveform
    // Whether a middle-drag pans the view.
    readonly property bool panning: waveform.panning
    // Whether a middle press holds it, from the press to the release.
    readonly property bool panPressed: waveform.panPressed
    // Where, in the scene, it was pressed, or let go.
    readonly property point panScenePosition: waveform.panScenePosition
    property bool playbackMarkerHovered: false
    // The pointer hides once the overlays have faded out, and stays so.
    // While a pan holds the plot it is a closed hand, as over the album
    // art's.
    readonly property int pointerCursorShape: !root.interactiveOverlaysVisible && root.interactiveOverlaysLevel <= 0
        ? Qt.BlankCursor
        : root.panning ? Qt.ClosedHandCursor
        : root.playbackMarkerHovered ? Qt.PointingHandCursor : Qt.ArrowCursor
    // The pane's waveform colours, or in a viewer the viewers', dark in both
    // themes (UiPalette's viewerWaveformPlot).
    readonly property var plotColors: root.viewerMode ? root.uiPalette.viewerPlotColors(1) : root.uiPalette.plotColors(1)
    readonly property bool _plotIsDark: ColorUtils.colorLuma(root.plotColors.plotBg) < 0.45
    // The lanes: one per channel in the per-channel view, one otherwise.
    readonly property int laneCount: waveform.viewMode === 1 ? Math.max(1, waveform.channelCount) : 1
    // Before any audio, with neither a track nor its channels, the pane is
    // at rest, as the spectrogram's: per channel, the lanes of
    // a stereo track, named, each with its centre line; the plot layer
    // gives them no Mute and Solo then. A track change keeps the lanes
    // while the new track's channels are not known yet.
    readonly property bool atRest: (root.uiBridge.currentTrackPath || "").length === 0
        && !(root.uiBridge.currentTrackChannels > 0)
    readonly property var laneLabels: {
        const labels = []
        const named = waveform.viewMode === 1
        for (let i = 0; i < root.laneCount; ++i) {
            labels.push(named ? root.channelLabel(i) : "")
        }
        return labels
    }
    // The lane the pointer is on, or -1.
    readonly property int hoveredLane: waveformHoverPosition.hovered
        ? PlotLanes.laneAt(waveformHoverPosition.position.y, root.laneCount, root.height)
        : -1
    // Kept for the tests and the per-channel lanes: the channel row the
    // pointer is on, or -1.
    readonly property int hoveredChannel: waveform.viewMode === 1 ? root.hoveredLane : -1
    // Where the pointer is on the plot, in the scene, while it is on it.
    readonly property point pointerScenePosition: waveformHoverPosition.scenePosition
    // Whether the pointer is on the plot, the seams between its lanes too,
    // or holds a button pressed on it: while it does, the crosshair shows
    // (WaveformEditorItem's pointerOn).
    readonly property bool pointerOn: waveform.pointerOn
    // Whether the plot waits for the track's overview.
    readonly property bool awaitingData: !root.uiBridge.waveformComplete
        && root.uiBridge.waveformCoverageSeconds <= 0
    // Whether the plot has drawn the track's waveform, or has none to wait
    // for (WaveformEditorItem's pictureReady): false from when it is shown
    // until its first frame that draws the track's detail of the view.
    readonly property bool pictureReady: waveform.pictureReady

    Accessible.role: Accessible.Graphic
    Accessible.name: I18n.i18nc("@label", "Waveform")
    Accessible.description: I18n.i18nc("@info", "Amplitude of the playing track over time")

    function channelLabel(index) {
        return ChannelLabels.label(waveform.channelCount, index,
                                   root.uiBridge.currentTrackChannelLabels || [])
    }

    Rectangle {
        objectName: "waveformFloor"
        anchors.fill: parent
        color: root.plotColors.plotBg
    }

    WaveformEditorItem {
        id: waveform
        objectName: "waveformEditorItem"
        // A wheel zoom is the pointer's activity too, also where it rests.
        onWheelZoomed: (scenePosition) => {
            if (root.pointerActivity) {
                root.pointerActivity(scenePosition.x, scenePosition.y)
            }
        }
        width: root.plotWidth
        height: root.height
        // Hidden too: the item decodes nothing while it is not shown, and
        // keeps the detail it has, so that the mode switch back draws it at
        // once. A new track while hidden clears it.
        audioTrack: root.uiBridge.audioTrack || 0
        sourcePath: root.uiBridge.currentTrackPath
        overviewData: root.uiBridge.waveformPeaksPacked
        overviewCoverageSeconds: root.uiBridge.waveformCoverageSeconds
        overviewComplete: root.uiBridge.waveformComplete
        clock: root.clock
        durationSeconds: root.uiBridge.durationSeconds
        playing: (root.uiBridge.playbackState || "") === "Playing"
        zoomEnabled: root.uiBridge.spectrogramZoomEnabled
        // The scale is the spectrogram's: on the waveform, time and level
        // labels collide with the data.
        gridEnabled: false
        crosshairEnabled: root.uiBridge.showSpectrogramCrosshair
            && (root.interactiveOverlaysVisible || root.interactiveOverlaysLevel > 0)
        crosshairOpacity: root.interactiveOverlaysLevel * root.crosshairLevel
        crosshairValueOpacity: root.crosshairValueLevel
        showFpsOverlay: root.uiBridge.showFps
        reservedCorner: root.reservedCorner
        laneHeadBounds: root.laneHeadBounds
        viewMode: root.uiBridge.spectrogramViewMode
        channelCountHint: root.atRest ? 2 : Math.max(1, root.uiBridge.currentTrackChannels)
        markerSeconds: root.markerSeconds
        // Per channel: a 64-bit mask loses its low bits as a QML number.
        mutedChannels: root.uiBridge.mutedChannels || []
        soloedChannels: root.uiBridge.soloedChannels || []
        // The waveform plot set: on the view colour, in the pane's waveform
        // colour, the seek bar's in a light theme and quieter in a dark one;
        // in a viewer, the dark theme's in both.
        readonly property color wave: root.viewerMode ? root.uiPalette.viewerPaneWave : root.uiPalette.paneWave
        backgroundColor: root.plotColors.plotBg
        waveformColor: waveform.wave
        mutedWaveformColor: ColorUtils.mixColor(waveform.wave, root.plotColors.plotBg, 0.65)
        // Before any audio each lane is a silent one: its centre line, and
        // the seam between lanes the stronger line, 1 px as all the
        // window's seams (UiPalette's waveformRestSeam).
        centerLineColor: root.atRest
            ? (root.viewerMode ? root.uiPalette.viewerWaveformRestLine : root.uiPalette.waveformRestLine)
            : ColorUtils.withAlpha(root.plotColors.plotText, 0.08)
        laneSeamColor: !root.atRest ? root.plotColors.plotLaneSeam
            : root.viewerMode ? root.uiPalette.viewerWaveformRestSeam : root.uiPalette.waveformRestSeam
        // The crosshair's readout on the plot's plates, as the
        // spectrogram's, and its dashes in the plot's text. Opaque, as the
        // spectrogram's are: the dashed line and the peaks showed through
        // the digits at the plot plates' 94 % (H22).
        readoutPlateColor: {
            const plate = root.plotColors.plotPlate
            return Qt.rgba(plate.r, plate.g, plate.b, 1)
        }
        readoutPlateEdgeColor: root.plotColors.plotPlateEdge
        readoutTextColor: root.plotColors.plotText
        readoutLineColor: root.plotColors.plotGuide
        textScale: root.textScale
        // On a dark plot: a light core in a black casing; on a light one: a
        // dark core in white.
        playheadColor: root._plotIsDark ? "#e8e8e8" : "#202326"
        playheadCasingColor: root._plotIsDark ? Qt.rgba(0, 0, 0, 0.6) : Qt.rgba(1, 1, 1, 0.85)
        playheadVisible: root.playheadVisible
        onSeekRequested: function(seconds) {
            if (root.seekCommitted) {
                root.seekCommitted(seconds)
            }
        }

        // The only hover handler over the waveform, and on the item itself.
        // The item takes hover for its crosshair, so a handler on a parent
        // never hears of the pointer. A hovered handler on an item above,
        // even one that lets hover through, keeps it from the item instead.
        HoverHandler {
            id: waveformHover
            objectName: "waveformSurfaceHoverHandler"
            cursorShape: root.pointerCursorShape
            // A touch ends without a hover leave for the item.
            onHoveredChanged: {
                if (!hovered) {
                    waveform.setHoverPosition(0, 0, false)
                }
            }
        }
        // The handler's point changes at every frame of playback, with the
        // pointer at rest (#907).
        HoverPosition {
            id: waveformHoverPosition
            handler: waveformHover
            onScenePositionChanged: {
                if (root.pointerActivity) {
                    root.pointerActivity(scenePosition.x, scenePosition.y)
                }
            }
        }
    }
}
