// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import FerrousUi 1.0
import org.kde.kirigami 2.20 as Kirigami
import "../components" as Components
import "." as Viewers
import "../logic/PlotLanes.js" as PlotLanes

// What is drawn on the visualization, in the plot's own colours: the lane
// labels with their Mute and Solo buttons, the mode switch, the level
// meter's column at the right end of each lane, and the pane's states
// (Analysing…, a file that ends early). The plot under it is
// `plotWidth` wide; the meter takes the rest while it is shown. The main
// pane and both viewers show the same layer.
Item {
    id: root
    objectName: "plotLayer"

    required property var uiBridge
    required property var uiPalette
    property var clock: null
    property int visualizationMode: 0
    property var pairController: null
    property var openMixerViewer: null
    readonly property bool levelsAvailable: !root.beforeAudio && root.visualizationMode < 2
        && root.laneCount > 1 && root.uiBridge.channelButtonsVisibility > 0
        && root.uiBridge.channelLevels !== undefined
    readonly property bool panAvailable: root.levelsAvailable && root.uiBridge.panChannels === root.laneCount
    readonly property var pans: root.uiBridge.channelPans || []
    readonly property var levels: root.uiBridge.channelLevels || []
    // A video can switch audio streams without starting another play.
    readonly property string levelSource: (root.uiBridge.currentPlaySerial || 0)
        + "/" + (root.uiBridge.audioTrack || 0)
    property int pinnedChannel: -1
    property Item previewHead: null
    readonly property int expandedChannel: {
        // A lane count change replaces even the heads whose indices survive.
        const head = root.previewHead || (root.pinnedChannel >= 0 && root.pinnedChannel < laneHeads.count
            ? laneHeads.itemAt(root.pinnedChannel) : null)
        return head && head.levelFits ? head.channelIndex : -1
    }
    property bool mixerRequested: false
    // The viewer relinquishes the plot before the pane's anchors resize
    // it. Remember where a request belongs when we open the larger view.
    property bool viewerOnly: false
    // The entire plate, including the space between controls, is a single
    // target. Give the pointer time to come back after a small excursion.
    Timer {
        interval: 350
        running: !!root.previewHead && !root.previewHead.holdsPreview
        onTriggered: root.previewHead = null
    }
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: root.visible && root.expandedChannel >= 0 && !levelMenu.visible
        onActivated: root.dismissLevel()
    }
    function dismissLevel() {
        root.viewerOnly = false
        root.previewHead = null
        root.pinnedChannel = -1
        root.mixerRequested = false
    }
    // Allow room for the reset action even before the mixer opens. A short
    // first lane can also lose part of its height to a viewer title strip.
    readonly property real levelRoom: root.plotWidth - root.laneHeadInset - 8
        - (root.controlsInViewer ? root.pairCorner.width
            : root.reservedCorner.width - root.meterWidth)
        - (root.mixerRequested ? 0 : root.uiPalette.toolButtonSize + 4)
    readonly property bool mixerFits: {
        const first = laneHeads.count ? laneHeads.itemAt(0) : null
        return !!first && first.mixerLevelFits && root.shortestLane() >= first.height + 2
            && first.y + first.height + 2 <= root.laneTop(1) + root.headInset(first.height)
    }
    readonly property bool mixerActive: root.levelsAvailable && root.mixerRequested && root.mixerFits
    function toggleMixer() {
        const close = root.mixerActive || (root.controlsInViewer && root.mixerRequested)
        const fits = root.mixerFits
        root.dismissLevel()
        if (close) return
        root.mixerRequested = true
        root.showInViewerIfNeeded(fits)
    }
    function showInViewerIfNeeded(fits) {
        root.viewerOnly = !fits && !root.controlsInViewer && !!root.openMixerViewer
        if (root.viewerOnly) root.openMixerViewer()
    }
    function toggleLevel(index) {
        root.mixerRequested = false
        // Pin before releasing the preview so the slider stays in place.
        root.pinnedChannel = root.pinnedChannel === index && root.expandedChannel === index ? -1 : index
        root.previewHead = null
        root.showInViewerIfNeeded(root.pinnedChannel < 0 || laneHeads.itemAt(index).levelFits)
    }
    onLevelsAvailableChanged: {
        if (!root.levelsAvailable) root.dismissLevel()
    }
    onControlsInViewerChanged: {
        if (!root.controlsInViewer && root.viewerOnly) root.dismissLevel()
    }
    onLaneCountChanged: {
        if (root.pinnedChannel >= root.laneCount) root.pinnedChannel = -1
        root.previewHead = null
    }
    property QtObject spectrum: null
    property size pairCorner: Qt.size(0, 0)
    property var setVisualizationMode: function(mode) {}
    // The lanes of the plot, and each one's label ("" for none).
    property int laneCount: 1
    property var laneLabels: []
    // A track of more than one channel shown as one lane, its channels
    // mixed: the lane is named "Mixed", on the lane heads' plate, so the one
    // trace says what it maps (unnamed, it read as one channel's or a mono
    // file's). It has no Mute or Solo, which are a channel's.
    readonly property bool mixedLane: root.visualizationMode < 2 && root.laneCount === 1 && (root.laneLabels[0] || "").length === 0
        && root.uiBridge.currentTrackChannels > 1
    readonly property var shownLaneLabels: root.mixedLane
        ? [I18n.i18nc("@label the plot's one lane, all of a track's channels mixed together", "Mixed")]
        : root.laneLabels
    // The lane under the pointer, from the plot, which takes hover; or -1.
    property int hoveredLane: -1
    // Whether the pointer is on the plot, from the plot itself (its
    // pointerOn): over it to its last pixel column, or holding a button
    // pressed on it, through a pan. The plot's crosshair shows while it
    // is, and the corner's row with it.
    property bool plotPointerOn: false
    // Whether the pointer is over the rest of the pane, from the item that
    // holds the plot and this layer: a handler here would take hover from
    // the plot.
    property bool paneHovered: false
    // Whether the viewer's controls show; the main pane's always do.
    property bool controlsVisible: true
    // Those controls as they fade (FullscreenControlsAutoHide's level),
    // which the mode switch and the lanes' buttons take as their opacity.
    property real controlsLevel: root.controlsVisible ? 1 : 0
    // In a viewer, whose controls show on the pointer's activity and hide
    // after it as one layer: the mode switch and the lanes' Mute and Solo
    // show whenever they do, on their level alone, rather than each on the
    // pointer over the pane or its lane, a moment apart.
    property bool controlsAutoHide: false
    property var pointerActivity: null
    // What the viewer keeps clear along the top edge, under its title strip:
    // the lane heads keep below it. Their labels do only while the controls
    // show; hidden, each is where its lane alone puts it.
    property real topInset: 0
    // How much larger than the window's the plot's own text is, the lane
    // heads': in a viewer over the whole screen, its strip's type scale
    // (UiPalette.fullscreenTextScale), so the screen has one (at the
    // window's size they were 12 px under the strip's 16 px); 1 elsewhere.
    property real textScale: 1
    // How far in from the plot's left edge the lane heads are: the plates'
    // inset, or under a viewer's title strip its title's, so that their
    // left edges are one line.
    property real laneHeadInset: root.plateInset
    // Whether the plot waits for the track's analysis.
    property bool analysing: false
    // Where the plot draws markerSeconds, NaN while it does not.
    property real markerX: NaN
    // The plot whose playhead shows, whose visibleStartSeconds and
    // visibleEndSeconds give the part of the track it shows, or null; and
    // the playing position, in seconds. Where the playhead is drawn across
    // the plot, `playheadX`, NaN where none shows on it: the lane heads'
    // plates thin while it crosses them (PlotLaneHead's playheadX). The
    // rolling spectrogram (its displayMode 0) draws none, nor does a plot
    // whose view is away from the position.
    property QtObject playheadPlot: null
    property real playheadSeconds: NaN
    readonly property real playheadX: {
        const plot = root.playheadPlot
        if (plot === null || plot.displayMode === 0 || !root.trackLoaded || !isFinite(root.playheadSeconds))
            return NaN
        const start = plot.visibleStartSeconds
        const end = plot.visibleEndSeconds
        if (!(end > start) || root.playheadSeconds < start || root.playheadSeconds > end)
            return NaN
        return (root.playheadSeconds - start) / (end - start) * root.plotWidth
    }
    // How far the drawn playhead can be from playheadX: the position moves
    // by the clock's steps (a device pixel of the seek bar), the plot's
    // playhead smoothly between them.
    readonly property real playheadSlack: {
        const plot = root.playheadPlot
        const step = root.clock ? root.clock.positionStepSeconds : 0
        if (plot === null || !(step > 0) || !(plot.visibleEndSeconds > plot.visibleStartSeconds))
            return 0
        return Math.ceil(step / (plot.visibleEndSeconds - plot.visibleStartSeconds) * root.plotWidth)
    }
    // Opens Recent Issues.
    property var openIssues: function() {}
    // The shown plot's zoom, 1 at the default, and what resets it. While it
    // is zoomed, a readout and Reset are left of the mode switch in the
    // main pane, and show with it; a viewer has them in its own controls,
    // in the same order.
    property real zoomLevel: 1.0
    property var resetZoom: null
    // Whether the user moved the view away from the playhead and it stays
    // there: the zoom's plate then says so, also at the default zoom, and
    // the corner's row shows at rest too. Never while autoscroll runs
    // (#655). Follow Playhead's shortcut is for its tooltip.
    property bool viewMoved: false
    property bool viewAutoscrolling: false
    // How long a frame of the window is, in ms: the corner's row leaves a
    // frame into its fade as the view follows the playhead again.
    property real frameInterval: 1000 / 60
    // Whether a middle press holds the plot, from the press to its release:
    // it leads to a pan or to autoscroll.
    property bool viewPanPressed: false
    // Where, in this layer, it was let go: hover goes to no one while the
    // button is held, so `pointerPosition` is where it was pressed until the
    // release brings the pointer's place.
    property point viewPanLetGoAt: Qt.point(0, 0)
    property string followShortcut: ""
    // Whether a viewer shows the mode switch and the zoom in its own
    // controls, on its corner plate or in its title strip: then they are
    // not on the plot, whose switch and zoom are the main pane's alone.
    property bool controlsInViewer: false
    // Whether the pointer is on the plate of those controls over the plot.
    property bool viewerPlateHovered: false

    // The mode's plot colours, also while the plot is bare, before any
    // audio and while it waits for its data: the floor is the mode's own
    // then too, so the first data never changes it.
    readonly property var plotColors: root.controlsInViewer ? root.uiPalette.viewerPlotColors(root.visualizationMode)
                                                            : root.uiPalette.plotColors(root.visualizationMode)
    readonly property bool meterShown: root.uiBridge.showLevelMeter
    // The meter takes its column of the plot's width while it is shown,
    // also when nothing plays: the plot narrows only when the option
    // changes.
    readonly property real meterWidth: root.meterShown ? levelMeter.implicitWidth : 0
    readonly property real plotWidth: Math.max(0, root.width - root.meterWidth)
    readonly property bool trackLoaded: (root.uiBridge.currentTrackPath || "").length > 0
        && (root.uiBridge.playbackState || "Stopped") !== "Stopped"
    // Before any audio: no track, and the plot is its bare floor.
    readonly property bool beforeAudio: (root.uiBridge.currentTrackPath || "").length === 0
    // Whether the pane's ground is at rest (SpectrogramSurface's
    // groundAtRest, which Main.qml gives it): the meter's column is that
    // ground, so that it is never black beside the indigo.
    property bool groundAtRest: root.beforeAudio
    // The time where the playing file is cut off, or -1.
    readonly property real cutSeconds: root.uiBridge.waveformEndsEarly
        ? root.uiBridge.waveformCoverageSeconds : -1
    // Two 1 px edges outside the plates leave 6 px between them.
    readonly property real plateGap: 8
    // At large fonts the mixer and zoom can run into Mute, Solo and
    // Volume. Measure the unexpanded head: slider widths themselves
    // depend on the corner we reserve here.
    readonly property real zoomRoom: {
        const first = laneHeads.count ? laneHeads.itemAt(0) : null
        if (!mixerPlate.visible || !first) return Infinity
        const headRight = first.x + first.baseWidth + first.buttonSize + first.platePadding
        return root.plotWidth - root.plateInset - headRight - mixerPlate.width - 2 * root.plateGap
    }
    readonly property bool wrapZoom: zoomPlate.visible
        && zoomPlate.width + root.plateGap + modeSwitch.width > root.zoomRoom

    // Reserve both rows for overlays when the mixer and zoom wrap.
    readonly property size reservedCorner: {
        if (root.controlsInViewer) return Qt.size(root.meterWidth, 0)
        const left = mixerPlate.visible ? mixerPlate.x : zoomPlate.visible ? zoomPlate.x : modeSwitch.x
        const bottom = zoomPlate.visible ? zoomPlate.y + zoomPlate.height : modeSwitch.y + modeSwitch.height
        return Qt.size(root.width - Math.min(left, modeSwitch.x) + 1, bottom + 1)
    }

    // Lanes shorter than this, such as each of 5.1's in the main window,
    // have compact heads: 72 px with the default font, where a full
    // head, as tall as the mode switch, would take half the lane.
    readonly property real compactLaneHeight: 4 * Kirigami.Units.gridUnit
    // A pane's heads are one size: compact when its shortest lane is
    // shorter than that (lane by lane, 5.1's 431 px gave L a 72 px lane
    // and a full head over five compact ones). A function, so that a head
    // made as the lane count changes is made at that count's size.
    function headsCompact() {
        return root.shortestLane() < root.compactLaneHeight
    }
    function shortestLane() {
        let least = root.height
        for (let index = 0; index < root.laneCount; ++index) {
            least = Math.min(least, root.laneHeight(index))
        }
        return least
    }
    // How far into its lane a head `headHeight` tall is: 5 px, as the mode
    // switch, or in lanes too short for that, centred on them, so that its
    // label never runs into the next lane.
    function headInset(headHeight) {
        const lane = root.shortestLane()
        return lane >= root.plateInset + headHeight
            ? root.plateInset : Math.floor((lane - headHeight) / 2)
    }
    // The widest of the lanes' labels, which every head's label cell is
    // wide enough for, so that M and S are at one x in every lane.
    readonly property real widestLabel: {
        // Read the font, for the width to follow it.
        laneLabelMetrics.font
        let widest = 0
        for (let index = 0; index < root.laneCount; ++index) {
            widest = Math.max(widest, laneLabelMetrics.advanceWidth(root.shownLaneLabels[index] || ""))
        }
        return widest
    }
    FontMetrics {
        id: laneLabelMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: (root.headsCompact() ? root.uiPalette.compactPointSize : root.uiPalette.smallPointSize)
            * root.textScale
        font.weight: Font.DemiBold
    }
    // The plates' inset from the plot's corners: the lane heads' and the
    // mode switch's, 5 px in the pane; in a viewer, the title strip's and
    // the viewer's corner plate's 8 px, so the window has one inset.
    readonly property int plateInset: root.controlsInViewer ? Kirigami.Units.largeSpacing : 5
    // Where the pointer is on the plot, in this layer's coordinates, while
    // `pointerKnown`: for the lane labels, which take no hover.
    property point pointerPosition: Qt.point(0, 0)
    property bool pointerKnown: false
    // Whether the pointer is on one of the plot's plates: a lane's label or
    // its buttons, the mixer, zoom or mode switch, or the viewer's own plate.
    readonly property bool plateHovered: {
        if ((pairOverlay.item && pairOverlay.item.channelHovered) || root.viewerPlateHovered || modeSwitch.pointerHovered
                || mixerHover.hovered || (zoomPlate.visible && zoomPlate.pointerHovered))
            return true
        for (let i = 0; i < laneHeads.count; ++i) {
            const head = laneHeads.itemAt(i)
            if (head && head.plateHovered)
                return true
        }
        return false
    }
    // How much of the plot's crosshair and its readout show: none while the
    // pointer is on a plate, where they ran under it and through it, nor
    // while autoscroll runs, whose pointer steers its speed rather than
    // reads the plot, as with the lane heads' buttons: its time churned
    // under the pointer at every frame, and went and came as the pointer
    // left the window and came back (H18). Fading over shortDuration,
    // OutCubic; at once with animations off.
    property real crosshairLevel: root.plateHovered || root.viewAutoscrolling ? 0 : 1
    Behavior on crosshairLevel {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }

    function laneTop(index) { return PlotLanes.top(index, root.laneCount, root.height) }
    function laneHeight(index) { return PlotLanes.laneHeight(index, root.laneCount, root.height) }

    // The lane the pane's messages (Analysing…, a file that ends early on
    // the spectrogram) are centred in: the middle one, or the upper of the
    // two middle ones.
    // Centred on the plot, stereo's and every even count's seam ran through
    // them, between the warning and its link (H26).
    readonly property int messageLane: Math.floor((Math.max(1, root.laneCount) - 1) / 2)
    // Where a message `height` tall is in it, on a whole pixel, in the plot.
    function messageY(height) {
        const centred = root.laneTop(root.messageLane) + (root.laneHeight(root.messageLane) - height) / 2
        return Math.round(Math.max(0, Math.min(root.height - height, centred)))
    }
    // Whether a message `height` tall, with its room around it, is longer
    // than its lane, as in a short pane of eight: then it is on an opaque
    // plate, which the seams it crosses go under.
    function messageNeedsPlate(height) {
        return height + 2 * Kirigami.Units.smallSpacing > root.laneHeight(root.messageLane)
    }

    // "4:02", as the Recent Issues entry says it.
    function formatCut(seconds) {
        const whole = Math.max(0, Math.floor(seconds))
        const hours = Math.floor(whole / 3600)
        const minutes = Math.floor(whole / 60) % 60
        const secs = String(whole % 60).padStart(2, "0")
        return hours > 0
            ? hours + ":" + String(minutes).padStart(2, "0") + ":" + secs
            : minutes + ":" + secs
    }

    // The corner is one row, which shows and hides together: the zoom's
    // plate and the mode switch, while the pointer is on the pane or
    // keyboard focus is on either, and at rest while the view is moved. On
    // the plot it shows on the plot's own state, the crosshair's, so that
    // the two show and hide together (on the lanes' hover, the row went at
    // the seam between the waveform's lanes while the crosshair stayed).
    // It also holds while autoscroll runs, which the pointer started on
    // the pane and takes to the window's edge: there it faded out, and in
    // again as autoscroll stopped on the moved view (H16). It adds nothing
    // to the row: "Not following" waits until autoscroll stops (#655).
    // While a viewer shows the plot, which has the row in its own controls,
    // the pane's row stays as the pane has it at rest, whatever the pointer
    // does in the viewer: it showed with the viewer's controls, and ran its
    // reveal as the viewer opened and, under the closing viewer, back out.
    readonly property bool cornerWanted: root.beforeAudio
        || (!root.controlsInViewer && (root.plotPointerOn || root.paneHovered || modeSwitch.pointerHovered
            || modeSwitch.focusInside || zoomPlate.focusInside || mixerHover.hovered
            || mixerButtons.focusInside || root.viewAutoscrolling || root.mixerActive))

    // As a view follows again, "Not following" leaves the plate as it came
    // (PlotZoomPlate's notice): with the row staying, its text fades out
    // as the plate narrows to its new width. With the row fading out, it
    // goes with the row, on the plate at its width as the whole row fades
    // from the view's cut (3): gone at the cut, the plate first took its
    // zoom's width at full opacity, 92 px narrower in a frame, and the row
    // faded after it, an exit in two beats; with only its words gone at
    // the cut, the plate faded at its width, an empty room of 89 px beside
    // the zoom (H23). Should the row come back as it goes, the notice leaves
    // as with the row staying. Autoscroll takes it at once, and so does a
    // plate that doesn't show.
    // One state, 0 none, 1 shown, 2 leaving, 3 going with the row, set here
    // alone: the plate's two flags of it, each bound to its own of this
    // layer's, changed one after the other as it ended, and its notice
    // showed between them (H17).
    property int _notice: 0
    // Whether the hand of a middle press holds the plot: from the press
    // until the pointer next moves after the release. It holds the plot,
    // not a lane's buttons, which no lane under it opens meanwhile: from
    // the drag's threshold alone, the head under it opened on the press,
    // closed as the pan began and opened again on the release (H20).
    // A seek on the plot (its right press) holds it as well, from the press
    // until the pointer next moves from where it pressed: it acts on the
    // data, not on a lane's buttons. A click that came with its pointer's
    // move, after a pan, opened lane L's Mute and Solo as the playhead
    // landed (H22). `_handSeekAt` is that press's place, or null while the
    // hold is a pan's, which `viewPanLetGoAt` ends.
    property bool _handHolds: false
    property var _handSeekAt: null
    onViewPanPressedChanged: {
        if (root.viewPanPressed) {
            root._handHolds = true
            root._handSeekAt = null
        }
    }
    // The plot seeks where the pointer pressed it.
    function plotSeeked() {
        root._handHolds = true
        root._handSeekAt = root.pointerPosition
    }
    onPointerPositionChanged: {
        if (!root._handHolds || root.viewPanPressed)
            return
        const at = root._handSeekAt !== null ? root._handSeekAt : root.viewPanLetGoAt
        if (root.pointerPosition.x !== at.x || root.pointerPosition.y !== at.y) {
            root._handHolds = false
            root._handSeekAt = null
        }
    }
    // Whether the row stays for a moved view: viewMoved, which the plates
    // take from here, after the notice's state and their fade's lead, so
    // that they hide with both.
    property bool _rowHeld: false
    // The lead the plates' reveal takes as the row hides with the view's
    // cut (PlotPlate's revealLead).
    property real _rowLead: 0
    onViewMovedChanged: {
        const shows = !root.viewAutoscrolling && !root.controlsInViewer && Kirigami.Units.shortDuration > 0
        root._notice = root.viewMoved ? 1
            : shows && root.cornerWanted && modeSwitch.revealLevel > 0 ? 2
            : shows && root._notice === 1 && zoomPlate.visible && zoomPlate.revealLevel > 0 ? 3
            : 0
        // Followed again with the row going, it goes from the frame that
        // shows the view's cut: Qt would show the fade's first step only in
        // the frame after it, the row standing whole over a view that
        // follows (the zoom plate's notice with it, notice 3).
        root._rowLead = !root.viewMoved && !root.cornerWanted && !root.viewAutoscrolling ? root.frameInterval : 0
        root._rowHeld = root.viewMoved
        root._rowLead = 0
    }
    onCornerWantedChanged: {
        if (root.cornerWanted && root._notice === 3)
            root._notice = root.viewAutoscrolling ? 0 : 2
    }
    onViewAutoscrollingChanged: {
        if (root.viewAutoscrolling && (root._notice === 2 || root._notice === 3))
            root._notice = 0
    }

    // What the lowest lane's head takes of that lane, from its top left,
    // for the plot's crosshair time to keep clear of; empty while it shows
    // none.
    readonly property rect lowestLaneHeadBounds: {
        if (pairOverlay.item) return pairOverlay.item.legendBounds
        const index = laneHeads.count - 1
        const head = index >= 0 ? laneHeads.itemAt(index) : null
        if (!head || !head.visible) {
            return Qt.rect(0, 0, 0, 0)
        }
        const bounds = head.occupiedBounds
        return Qt.rect(head.x + bounds.x, head.y - root.laneTop(index) + bounds.y,
                       bounds.width, bounds.height)
    }

    // How far down from their lanes' tops the heads reach, at most, their
    // plates whether shown or not, so that the lines of the lanes at rest,
    // which keep under it, never move with those.
    readonly property real laneHeadsFoot: {
        let foot = 0
        for (let index = 0; index < laneHeads.count; ++index) {
            const head = laneHeads.itemAt(index)
            if (head && head.visible) {
                foot = Math.max(foot, head.y + head.height + 1 - root.laneTop(index))
            }
        }
        return foot
    }

    Loader {
        id: pairOverlay
        active: root.visualizationMode >= 2 && root.pairController !== null
        width: root.plotWidth
        height: root.height
        z: 1
        sourceComponent: Viewers.SpectralPairOverlay {
            controller: root.pairController
            colors: root.plotColors
            topInset: root.topInset
            plot: root.spectrum
            corner: root.pairCorner
            cornerShown: root.controlsInViewer ? root.controlsLevel > 0
                : (modeSwitch.visible && modeSwitch.opacity > 0)
                  || (zoomPlate.visible && zoomPlate.opacity > 0)
            readoutY: root.plotPointerOn && root.uiBridge.showSpectrogramCrosshair
                ? root.pointerPosition.y : -100
            controlsLevel: root.controlsLevel
        }
    }

    Components.AppMenu {
        id: levelMenu
        objectName: "channelLevelMenu"
        property int channel: -1
        property string source: ""
        readonly property bool current: source === root.levelSource && root.levelsAvailable
            && channel >= 0 && channel < root.laneCount
        onCurrentChanged: if (!current) close()
        Components.AppMenuItem {
            text: I18n.i18nc("@action:inmenu", "Reset Channel Level")
            enabled: levelMenu.current && (root.levels[levelMenu.channel] || 0) > 0
            onTriggered: root.uiBridge.setChannelLevel(levelMenu.channel, 0)
        }
        Components.AppMenuItem {
            text: I18n.i18nc("@action:inmenu", "Reset All Channel Levels")
            enabled: levelMenu.current && root.levels.length > 0
            onTriggered: root.uiBridge.resetChannelLevels()
        }
        Components.AppMenuItem {
            text: I18n.i18nc("@action:inmenu center the stereo pan", "Center Channel")
            visible: root.panAvailable
            enabled: visible && levelMenu.current && !!root.pans[levelMenu.channel]
            onTriggered: root.uiBridge.setChannelPan(levelMenu.channel, 0)
        }
        Components.AppMenuItem {
            text: I18n.i18nc("@action:inmenu center the stereo pan", "Center All Channels")
            visible: root.panAvailable
            enabled: visible && levelMenu.current && root.pans.length > 0
            onTriggered: root.uiBridge.resetChannelPans()
        }
    }

    // The lane controls are the plot's first Tab stops.
    Repeater {
        id: laneHeads
        model: root.laneCount

        delegate: Components.PlotLaneHead {
            id: laneHead
            required property int index
            // How much lower than in the other lanes the head is in this
            // one, as a viewer's title strip reaches into it.
            readonly property real stripShift: Math.max(0, root.topInset - root.laneTop(index))
            objectName: "plotLaneHead"
            // Over the other lanes' labels while its plate shows, which in
            // lanes shorter than it lies on theirs.
            z: buttonsShown ? 1.5 : 1
            x: root.laneHeadInset
            laneRoom: root.shortestLane()
            plateShift: Math.max(root.topInset - y, Math.min(0, root.height - y - height))
            // The plate 5 px in, as the mode switch, whose height it has,
            // and the label centred in it.
            y: Math.max(root.laneTop(index), root.topInset) + root.headInset(height)
            // The label at rest as far in from the lane's left as from its
            // top: a short lane's plate is less far down; a viewer's heads
            // are further in, on its title's line.
            labelX: Math.max(0, labelY + root.headInset(height) - root.laneHeadInset)
            widestLabel: root.widestLabel
            visible: label.length > 0
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            label: root.shownLaneLabels[index] || ""
            channelIndex: index
            compact: root.headsCompact()
            textScale: root.textScale
            levelAvailable: root.levelsAvailable && index < 64
            levelRoom: root.levelRoom
            mixerActive: root.mixerActive
            levelPinned: root.pinnedChannel === index && levelFits
            levelExpanded: root.mixerActive || root.expandedChannel === index
            attenuation: root.levels[index] || 0
            panAvailable: root.panAvailable
            panValue: root.pans[index] || 0
            onChangePan: value => root.uiBridge.setChannelPan(index, value)
            levelSource: root.levelSource
            menuOpen: levelMenu.visible && levelMenu.channel === index
            onToggleLevel: root.toggleLevel(index)
            onDismissLevel: root.dismissLevel()
            onPreviewLevel: {
                if (root.pinnedChannel < 0 && !root.mixerActive && !levelMenu.visible
                        && !root.viewAutoscrolling && !root._handHolds
                        && (!root.previewHead || !root.previewHead.holdsPreview))
                    root.previewHead = laneHead
            }
            onChangeLevel: attenuation => root.uiBridge.setChannelLevel(index, attenuation)
            onOpenLevelMenu: function(anchor, position) {
                levelMenu.source = root.levelSource
                levelMenu.channel = index
                const at = anchor.mapToItem(root, position)
                levelMenu.popupAt(root, at.x, at.y)
            }
            muted: (root.uiBridge.mutedChannels || [])[index] === true
            soloed: (root.uiBridge.soloedChannels || [])[index] === true
            // Before any audio the lanes at rest are named, with nothing
            // to mute or solo yet, and the mixed lane has no channel's.
            buttonsVisibility: root.beforeAudio || root.mixedLane ? 0 : root.uiBridge.channelButtonsVisibility
            controlsShown: root.controlsVisible
            controlsLevel: root.controlsLevel
            revealedWithControls: root.controlsAutoHide
            // Not while autoscroll runs, whose pointer steers its speed
            // across the lanes, not at their buttons: their plates came
            // and went as it crossed them (H17). Nor while a middle press
            // holds the plot (_handHolds): they opened under its drag (H19).
            laneHovered: root.hoveredLane === index && !root.viewAutoscrolling
                && !root._handHolds
            pointerPosition: root.pointerPosition
            pointerKnown: root.pointerKnown
            pointerActivity: root.pointerActivity
            playheadX: root.playheadX
            crossingMargin: 6 + root.playheadSlack
            toolTipBounds: root
            toggleMute: function() { root.uiBridge.toggleChannelMute(index) }
            toggleSolo: function() { root.uiBridge.soloChannel(index) }
            // The label has two places where the strip reaches into the
            // lane, under the strip and, with the controls hidden, as far
            // into the lane as the others' (left under a strip that was
            // gone, it was stranded 38 px down, in the state a listener sees
            // most). It cross-fades between them on the controls' level, so
            // nothing travels or jumps as the strip shows and hides: under
            // the strip it stays in its head as the other lanes' labels do,
            // and it goes over to its place at rest once the strip is out of
            // that place (PlotLanes).
            readonly property real underStrip: laneHead.stripShift > 0
                ? PlotLanes.labelUnderStripLevel(root.controlsLevel) : 1
            readonly property real atRest: laneHead.stripShift > 0
                ? PlotLanes.labelAtRestLevel(root.controlsLevel) : 0
            labelLevel: laneHead.underStrip

            Components.PlotPlate {
                objectName: "plotLaneRestLabel"
                x: laneHead.labelX
                y: laneHead.labelY - laneHead.stripShift
                width: laneHead.labelWidth
                visible: laneHead.atRest > 0
                fadeLevel: laneHead.atRest
                // Its fill thins with the head's while the playhead
                // crosses it, its letter whole.
                backgroundLevel: laneHead.shownFillLevel
                // And its letter on its own backing while the playhead
                // crosses it, as the head's.
                glyphBacked: laneHead.glyphCrossed
                plotColors: root.plotColors
                uiPalette: root.uiPalette
                text: laneHead.label
                compact: laneHead.compact
                textScale: laneHead.textScale
                // The head's label is the one that is read.
                Accessible.ignored: true
            }
        }
    }

    // Keep the mixer separate from the four views. Reset appears on
    // its left, so the toggle, zoom and views stay under the pointer.
    Components.PlotPlate {
        id: mixerPlate
        objectName: "channelMixerPlate"
        z: 2
        anchors.top: zoomPlate.top
        anchors.right: zoomPlate.visible ? zoomPlate.left : modeSwitch.left
        anchors.rightMargin: root.plateGap
        padding: modeSwitch.padding
        visible: modeSwitch.visible && root.levelsAvailable
        revealed: modeSwitch.revealed
        revealLead: root._rowLead
        fadeLevel: root.controlsLevel
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        Accessible.name: I18n.i18nc("@action:button", "Channel Mixer")

        HoverHandler {
            id: mixerHover
        }
        HoverPosition {
            handler: mixerHover
            onScenePositionChanged: {
                if (root.pointerActivity)
                    root.pointerActivity(scenePosition.x, scenePosition.y)
            }
        }
        Components.ChannelMixerButtons {
            id: mixerButtons
            mixer: root
            plate: mixerPlate
            plotColors: root.plotColors
            uiPalette: root.uiPalette
        }
    }

    // The zoom, left of the mode switch or below it in a narrow pane,
    // shows and hides with the switch (shown without it, it floated 68 px
    // from the corner). At rest the seek bar's band is the zoom's cue, and
    // the wheel zooms with the pointer on the pane, where the readout
    // shows as it changes. It keeps its place and its Tab stop while it is
    // hidden. "Not following" grows it to the left, so Reset never moves
    // from under the pointer.
    Components.PlotZoomPlate {
        id: zoomPlate
        z: 2
        anchors.top: root.wrapZoom ? modeSwitch.bottom : modeSwitch.top
        anchors.topMargin: root.wrapZoom ? root.plateGap : 0
        anchors.right: root.wrapZoom ? modeSwitch.right : modeSwitch.left
        anchors.rightMargin: root.wrapZoom ? 0 : root.plateGap
        maximumWidth: root.zoomRoom
        available: !root.controlsInViewer && (root.controlsVisible || root.controlsLevel > 0)
        revealed: modeSwitch.revealed
        revealLead: root._rowLead
        fadeLevel: root.controlsLevel
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        zoomLevel: root.zoomLevel
        resetView: root.resetZoom
        notice: root._notice
        onNoticeLeft: root._notice = 0
        followShortcut: root.followShortcut
        pointerActivity: root.pointerActivity
        toolTipBounds: root
    }

    // The mode switch, last in the plot's Tab order, after each lane's
    // controls, the mixer and the zoom's Reset, declared before it: the
    // order goes down the lanes at the left, then along the corner's row to
    // the right (with the switch first, Tab went from the far right to the
    // first lane's Mute at the far left, and on down the lanes).
    // It shows while the pointer is over the pane or keyboard
    // focus is on it, as Mute and Solo do: in rolling mode, its corner is
    // the newest part of the plot. Before any audio the plot has nothing
    // to cover, and the switch shows, so a mode can be picked first. A
    // viewer has a switch of its own.
    Components.PlotModeSwitch {
        id: modeSwitch
        z: 2
        anchors.top: parent.top
        anchors.right: parent.right
        // 5 px in, as the lane heads are, their plates' tops on one line
        // with its own.
        anchors.topMargin: root.topInset + root.plateInset
        anchors.rightMargin: (root.meterShown ? root.meterWidth : 0) + root.plateInset
        // Not in a viewer, which has it in its own controls. It comes back
        // to the pane at the level of those; hidden, it takes no pointer.
        visible: !root.controlsInViewer && (root.controlsVisible || root.controlsLevel > 0)
        revealed: root.cornerWanted || root._rowHeld
        revealLead: root._rowLead
        fadeLevel: root.controlsLevel
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        pairAvailable: root.pairController !== null && root.pairController.pairAvailable
        selectedMode: root.visualizationMode
        setMode: root.setVisualizationMode
        pointerActivity: root.pointerActivity
        toolTipBounds: root
    }

    // Analysing…: before the plot has the track's first data. Data that
    // comes within a moment, as after a track change or a seek, shows no
    // message, like any busy indicator.
    readonly property bool _awaiting: root.analysing && root.trackLoaded && root.cutSeconds < 0
    property bool _analysingShown: false
    on_AwaitingChanged: {
        if (!root._awaiting) {
            analysingDelay.stop()
            root._analysingShown = false
        } else {
            analysingDelay.restart()
        }
    }
    Timer {
        id: analysingDelay
        interval: Kirigami.Units.humanMoment / 5
        onTriggered: root._analysingShown = root._awaiting
    }
    Component.onCompleted: {
        root._notice = root.viewMoved ? 1 : 0
        root._rowHeld = root.viewMoved
        if (root._awaiting) {
            analysingDelay.restart()
        }
    }

    // Over the plot, a Text rather than a Label: the desktop style's Label
    // has a hover handler, which would take the hover from the view. Unlike
    // a Label, a Text is not read by assistive technology unless it says so.
    Rectangle {
        objectName: "plotAnalysingPlate"
        z: 1
        visible: analysingText.visible && root.messageNeedsPlate(analysingText.height)
        x: analysingText.x - Kirigami.Units.largeSpacing
        y: analysingText.y - Kirigami.Units.smallSpacing
        width: analysingText.width + 2 * Kirigami.Units.largeSpacing
        height: analysingText.height + 2 * Kirigami.Units.smallSpacing
        radius: 4
        color: Qt.rgba(root.plotColors.plotPlate.r, root.plotColors.plotPlate.g, root.plotColors.plotPlate.b, 1)
        border.width: 1
        border.color: root.plotColors.plotPlateEdge
    }

    Text {
        id: analysingText
        objectName: "plotAnalysingText"
        z: 1
        x: Math.round((root.plotWidth - width) / 2)
        y: root.messageY(height)
        visible: root._analysingShown
        textFormat: Text.PlainText
        text: I18n.i18nc("@info:status the visualization waits for its data", "Analysing…")
        font: root.uiPalette.baseFont
        color: root.plotColors.plotTextSecondary
        Accessible.role: Accessible.StaticText
        Accessible.name: text
    }

    // A file that ends early: across the empty part of the plot after the
    // cut, with the Recent Issues entry it matches. The spectrogram's seams
    // run on past the cut, so there it is in the messages' lane; the
    // waveform draws nothing past it, seams neither, so there it is centred
    // on the whole height of that bare part (in the lane, it floated high
    // over nothing in stereo, H29).
    Item {
        id: endsEarly
        objectName: "plotEndsEarly"
        z: 1
        readonly property real cutEdge: Math.max(0, Math.ceil(root.markerX) + 1)
        readonly property bool undivided: root.visualizationMode === 1
        x: cutEdge
        width: Math.max(0, root.plotWidth - cutEdge)
        height: root.height
        visible: root.cutSeconds >= 0 && !isNaN(root.markerX)
            && width >= endsEarlyColumn.implicitWidth + 2 * Kirigami.Units.largeSpacing

        Rectangle {
            objectName: "plotEndsEarlyPlate"
            visible: !endsEarly.undivided && root.messageNeedsPlate(endsEarlyColumn.height)
            x: endsEarlyColumn.x - Kirigami.Units.largeSpacing
            y: endsEarlyColumn.y - Kirigami.Units.smallSpacing
            width: endsEarlyColumn.width + 2 * Kirigami.Units.largeSpacing
            height: endsEarlyColumn.height + 2 * Kirigami.Units.smallSpacing
            radius: 4
            color: Qt.rgba(root.plotColors.plotPlate.r, root.plotColors.plotPlate.g, root.plotColors.plotPlate.b, 1)
            border.width: 1
            border.color: root.plotColors.plotPlateEdge
        }

        Column {
            id: endsEarlyColumn
            objectName: "plotEndsEarlyColumn"
            x: Math.round((parent.width - width) / 2)
            y: endsEarly.undivided
                ? Math.round(Math.max(0, (parent.height - height) / 2))
                : root.messageY(height)
            spacing: Kirigami.Units.smallSpacing

            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 6

                Kirigami.Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    width: 14
                    height: 14
                    source: "dialog-warning-symbolic"
                    isMask: true
                    color: root.plotColors.plotTextSecondary
                }

                Text {
                    objectName: "plotEndsEarlyText"
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@info %1 is a time in the track, such as 4:02",
                                     "The file ends at %1.", root.formatCut(root.cutSeconds))
                    font: root.uiPalette.baseFont
                    color: root.plotColors.plotTextSecondary
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text
                }
            }

            Label {
                id: issuesLink
                objectName: "plotEndsEarlyLink"
                anchors.horizontalCenter: parent.horizontalCenter
                textFormat: Text.PlainText
                text: I18n.i18nc("@action:button", "Show in Recent Issues")
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.baseFont.pointSize
                font.underline: activeFocus || linkArea.containsMouse
                color: root.plotColors.plotLink
                activeFocusOnTab: true
                Accessible.role: Accessible.Link
                Accessible.name: text
                Accessible.focusable: true
                Accessible.onPressAction: root.openIssues()
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                            || event.key === Qt.Key_Space) {
                        root.openIssues()
                        event.accepted = true
                    }
                }

                MouseArea {
                    id: linkArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.openIssues()
                }
            }
        }
    }

    LevelMeterItem {
        id: levelMeter
        objectName: "levelMeter"
        Accessible.role: Accessible.Graphic
        Accessible.name: I18n.i18nc("@label", "Level meter")
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: implicitWidth
        visible: root.meterShown
        laneCount: root.laneCount
        // Playing: paused, stopped or with no track, the column is a trough
        // with the marks' ticks alone, still reserved.
        active: root.trackLoaded && root.uiBridge.connected
            && root.uiBridge.playbackState === "Playing"
        audioTrack: root.uiBridge.audioTrack || 0
        sourcePath: visible && root.trackLoaded ? root.uiBridge.currentTrackPath : ""
        clock: root.clock
        durationSeconds: root.uiBridge.durationSeconds
        playing: root.uiBridge.connected && root.uiBridge.playbackState === "Playing"
        channelCountHint: root.uiBridge.currentTrackChannels > 0 ? root.uiBridge.currentTrackChannels : 2
        readoutWanted: meterLanes.hoveredLane >= 0
        // On the pane's ground at rest, as its trough.
        backgroundColor: root.groundAtRest ? root.plotColors.meterRestTrough : root.plotColors.plotBg
        seamColor: root.plotColors.plotLaneSeam
        gapColor: root.plotColors.meterSeam
        // Before any audio, since launch or since the queue was cleared
        // (beforeAudio: no track path, the pane at rest with its rest
        // lines), the track is the plot's floor and its marks the rest
        // lines' colour; from the first track on, the lit trough and its
        // ticks, paused and stopped with a track too.
        troughColor: root.beforeAudio ? root.plotColors.meterRestTrough : root.plotColors.meterTrough
        fillColor: root.plotColors.meterFill
        peakColor: root.plotColors.meterPeak
        clipOffColor: root.plotColors.meterClipOff
        clipColor: root.uiPalette.negative
        tickColor: root.beforeAudio ? root.plotColors.meterRestTick : root.plotColors.meterTick
        // The column's ground beside the seam, at rest too: no edge.
        keylineColor: root.groundAtRest ? root.plotColors.meterRestTrough : root.plotColors.meterKeyline
        // One geometry in both modes; only the colours differ. Out to the
        // pane's edge, in the main window and in the viewers alike: its
        // column is far wider than the queue's scrollbar above it.

        // The only hover handler over the meter's column, as on the
        // waveform: a hovered handler on an item above keeps the hover from
        // one under it. The lanes' tooltips follow it, and the pointer on
        // the column, its lanes and the seams between them, is the
        // pointer's activity, as on the plot beside it (each lane's own
        // handler took it, and a viewer's controls stayed hidden there).
        HoverHandler {
            id: meterColumnHover
        }
        // The handler's point changes at every frame of playback, with the
        // pointer at rest (#907).
        HoverPosition {
            id: meterColumnHoverPosition
            handler: meterColumnHover
            onScenePositionChanged: {
                if (root.pointerActivity) {
                    root.pointerActivity(scenePosition.x, scenePosition.y)
                }
            }
        }
    }

    // Each lane's column, for its tooltip and for assistive technology:
    // the channel and its levels in dB.
    Repeater {
        id: meterLanes
        // The lane under the pointer on the column, or -1, on a seam too.
        readonly property int hoveredLane: meterColumnHoverPosition.hovered
            ? PlotLanes.laneAt(meterColumnHoverPosition.position.y, root.laneCount, levelMeter.height)
            : -1
        model: root.meterShown ? root.laneCount : 0

        delegate: Item {
            id: meterLane
            required property int index
            readonly property var readout: {
                levelMeter.readoutRevision
                return levelMeter.laneReadout(index)
            }
            readonly property string channel: root.laneLabels[index] || ""
            readonly property string levelsText: {
                const level = meterLane.readout.level
                const peak = meterLane.readout.peak
                const parts = [I18n.i18nc("@info:tooltip level meter; %1 is a level", "Level %1",
                                          root.formatDecibels(level)),
                               I18n.i18nc("@info:tooltip level meter; %1 is a level", "peak %1",
                                          root.formatDecibels(peak))]
                if (meterLane.readout.clipping) {
                    parts.push(I18n.i18nc("@info:tooltip level meter", "clipping"))
                }
                return parts.join(", ")
            }
            // The value interface of assistive technology reads these.
            readonly property real value: isFinite(meterLane.readout.level)
                ? Math.round(meterLane.readout.level * 10) / 10 : -60
            readonly property real from: -60
            readonly property real to: 0

            objectName: "levelMeterLane"
            x: root.width - levelMeter.width
            y: root.laneTop(index)
            width: levelMeter.width
            height: root.laneHeight(index)

            Accessible.role: Accessible.ProgressBar
            Accessible.name: meterLane.channel.length > 0
                ? I18n.i18nc("@label %1 is a channel", "Level of %1", meterLane.channel)
                : I18n.i18nc("@label", "Level")
            Accessible.description: meterLane.levelsText

            readonly property string toolTipText: meterLane.channel.length > 0
                ? I18n.i18nc("@info:tooltip %1 is a channel, %2 its levels", "%1: %2",
                             meterLane.channel, meterLane.levelsText)
                : meterLane.levelsText
        }
    }

    // Updating an attached tooltip's text can restart the shared popup.
    // Keep one popup beside the column and update only its label as the
    // levels change. Its changing width never puts it under the pointer.
    Components.PlainToolTip {
        id: meterTip
        objectName: "levelMeterToolTip"
        readonly property Item lane: meterLanes.hoveredLane >= 0 && meterLanes.hoveredLane < meterLanes.count
            ? meterLanes.itemAt(meterLanes.hoveredLane) : null
        parent: levelMeter
        x: -implicitWidth - Kirigami.Units.smallSpacing
        y: lane ? lane.y + (lane.height - implicitHeight) / 2 : 0
        delay: Kirigami.Units.toolTipDelay
        timeout: -1
        visible: levelMeter.visible && lane !== null
        message: lane ? lane.toolTipText : ""
    }

    // "−12.3 dB", or "−∞ dB" below the meter's floor.
    function formatDecibels(db) {
        if (!isFinite(db)) {
            return I18n.i18nc("@info:tooltip level in decibels; %1 is a number", "%1 dB",
                              "−∞")
        }
        const rounded = Math.round(db * 10) / 10
        const text = Math.abs(rounded).toFixed(1)
        return I18n.i18nc("@info:tooltip level in decibels; %1 is a number", "%1 dB",
                          rounded < 0 ? "−" + text : text)
    }
}
