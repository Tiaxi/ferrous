// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../logic/ColorUtils.js" as ColorUtils
import "." as Components
import "../logic/ChannelLabels.js" as ChannelLabels

// A lane's head: one plate, as the mode switch's and as tall, with the
// lane's label in a cell of its own, a 1 px divider, and Mute and Solo (a
// label's chip beside a taller plate of buttons read as two stickers). The
// cell is as wide as the pane's widest label wants (`widestLabel`), so that
// M and S are at one x in every lane (by each lane's label they wandered
// 12 px from L to LFE). The plate shows while the pointer is on the lane or
// the plate, and while keyboard focus is on either button, and in a viewer
// with its controls; hidden, the buttons stay Tab stops, so the keyboard
// reveals them. At rest the label alone shows, on a chip in the cell's
// place, as far in from the plate's left as from its top, so that it sits
// in the lane's corner as far from the top as from the side (centred in
// the plate's height, it sat 6 px lower than in, H26), and nothing moves as
// Mute and Solo show. The chip and the plate are one shape, the head's
// backing, which grows from the chip's place to the plate's as Mute and
// Solo come in, and back as they go: with a fill and an edge each, the chip
// cross-fading into the plate, the reveal showed the chip's box nested in
// the plate's for its middle frames.
// A `compact` head, in a short lane, such as each of 5.1's in the main
// window, has a 16 px label with 11 px text and 20 px buttons,
// larger with a larger font, and its buttons show only on the pointer or
// keyboard focus, not with a viewer's controls: there, every lane's would
// show at once and crowd the lanes. A lane that is muted or soloed keeps
// its buttons shown, compact or not, so the checked one says why the lane
// is silent, or why the others are, and is there to undo it (a muted
// lane and one silenced by another's Solo looked the same).
// While the playhead crosses the head, as it does in the centred view at a
// track's start, from the plot's left edge, the plate's fill and edge thin
// to `crossedFillLevel`, so the playhead reads through them and not behind
// them (it threaded through every lane's plate, eight in 7.1, for about a
// second). The label and the M and S glyphs never dim: with the whole head
// at 35 %, every lane's letter fell to 2.76:1 at each track's start. A head
// that says something the listener did keeps its fill whole: a checked Mute
// or Solo, and a head the pointer or the keyboard is at.
// While the playhead crosses the label's letters themselves, they stand on
// a backing of their own, the plate's colour, opaque, a little larger than
// they are (PlotPlate's glyphBacked): through the thinned plate the line
// ran through the channel's letter, as through the R of a quiet lane, and
// joined its strokes. The playhead still reads through the plate over and
// under the letters.
Item {
    id: root

    required property var plotColors
    required property var uiPalette
    required property string label
    // The channel by name, for what Mute and Solo say and are called: "Mute
    // Left", not "Mute L", which a screen reader spelled out.
    readonly property string channelName: ChannelLabels.name(root.label)
    required property int channelIndex
    property bool levelAvailable: false
    property bool levelExpanded: false
    property bool levelPinned: false
    property bool mixerActive: false
    property int attenuation: 0
    property bool panAvailable: false
    property int panValue: 0
    signal changePan(int value)
    property string levelSource: ""
    property bool menuOpen: false
    property real levelRoom: 0
    signal toggleLevel()
    signal previewLevel()
    signal dismissLevel()
    signal changeLevel(int attenuation)
    signal openLevelMenu(Item anchor, point position)
    readonly property real sliderMinimum: level.minimumWidth
        + (panAvailable ? pan.minimumWidth + platePadding : 0)
    readonly property real sliderRoom: levelRoom - collapsedWidth - platePadding
    readonly property real extraSliderWidth: Math.max(0, Math.min(uiPalette.scaledSize(48),
        (sliderRoom - sliderMinimum) / 2))
    readonly property bool levelFits: sliderRoom >= sliderMinimum
    readonly property bool mixerLevelFits: levelRoom - baseWidth - platePadding >= sliderMinimum
    readonly property bool sliderShown: levelAvailable && levelExpanded && levelFits
    readonly property bool holdsPreview: root.plateHovered || root.menuOpen || level.adjusting || pan.adjusting
    property bool muted: false
    property bool soloed: false
    // Never (0), on the pointer or keyboard focus (1), or always (2), as
    // Settings › Display › Channel buttons say.
    property int buttonsVisibility: 1
    // Whether a viewer shows its controls: hidden, the buttons fade out with
    // them, whatever `buttonsVisibility` says, and then take no pointer.
    property bool controlsShown: true
    // The viewer's controls as they fade, which the buttons fade with.
    property real controlsLevel: root.controlsShown ? 1 : 0
    // In a viewer, buttons that show on the pointer show with the viewer's
    // controls, which the pointer's activity shows, on their level alone.
    property bool revealedWithControls: false
    // How much of the label shows here: less where the plot layer fades it
    // over to another place. Its backing, the chip, fades with it.
    property real labelLevel: 1
    property bool compact: false
    // How much larger than the window's its text is: a viewer's over the
    // whole screen, on its strip's type scale; 1 elsewhere.
    property real textScale: 1
    // The height of the lane, which the label keeps within where that is
    // shorter than it, and how far the plate is moved from the label's
    // centre to stay in the plot, in lanes shorter than it.
    property real laneRoom: Infinity
    property real plateShift: 0
    // The width of the widest label of the pane, in the labels' font.
    property real widestLabel: labelMetrics.advanceWidth(root.label)
    property bool laneHovered: false
    property var toggleMute: function() {}
    property var toggleSolo: function() {}
    property var pointerActivity: null
    // The pane, which the buttons' tooltips keep inside.
    property Item toolTipBounds: null
    readonly property bool focusInside: muteButton.activeFocus || soloButton.activeFocus
        || volumeButton.activeFocus || level.focusInside || pan.focusInside
    // Where the pointer is over the plot, in the head's parent's
    // coordinates, while `pointerKnown`: the label takes no hover of its
    // own, which would take it from the plot under it and its crosshair.
    property point pointerPosition: Qt.point(0, 0)
    property bool pointerKnown: false
    // Where the playhead is drawn, in the head's parent's coordinates, NaN
    // where none shows; and whether it crosses what of the head shows, the
    // plate or the label's chip, or comes within crossingMargin of it.
    property real playheadX: NaN
    property real crossingMargin: 6
    readonly property bool playheadCrossing: {
        if (!isFinite(root.playheadX) || !root.visible)
            return false
        const plateShows = buttons.visible && buttons.shownLevel > 0
        const left = root.x + (plateShows ? 0 : root.labelX)
        const right = plateShows ? root.x + root.plateWidth : left + root.labelWidth
        return root.playheadX >= left - root.crossingMargin && root.playheadX <= right + root.crossingMargin
    }
    // Whether the playhead crosses the label's letters, or comes within
    // crossingMargin of their backing (PlotPlate's glyphBackingRect), which
    // is at the same x at rest and on the plate: at once, with no fade, as
    // the playhead is there within a frame or two of the margin.
    readonly property bool glyphCrossed: {
        if (!isFinite(root.playheadX) || !root.visible)
            return false
        const left = root.x + labelPlate.x + labelPlate.glyphBackingRect.x
        return root.playheadX >= left - root.crossingMargin
            && root.playheadX <= left + labelPlate.glyphBackingRect.width + root.crossingMargin
    }
    readonly property bool keepsWhole: root.sliderShown || root.muted || root.soloed || root.laneHovered
        || root.plateHovered || root.focusInside
    // The least of the plate's fill that keeps the label 4.5:1 over the
    // brightest the plot draws behind it: #ececec on the spectrogram's
    // plate at 75 % over the colour map's white is 5.0:1 (at 35 %, 1.7:1),
    // and the playhead's core shows through at a third of its strength.
    readonly property real crossedFillLevel: 0.75
    // How much of the plate's fill and edge shows: never the text's.
    readonly property real fillLevel: root.playheadCrossing && !root.keepsWhole ? root.crossedFillLevel : 1
    property real shownFillLevel: root.fillLevel
    Behavior on shownFillLevel {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    readonly property bool labelHovered: {
        if (!root.pointerKnown)
            return false
        const onPlate = buttons.visible && root.buttonsShown
        const plate = onPlate ? Qt.rect(0, buttons.y, buttons.width, buttons.height)
                              : Qt.rect(labelPlate.x, labelPlate.y, labelPlate.width, labelPlate.height)
        const x = root.pointerPosition.x - root.x
        const y = root.pointerPosition.y - root.y
        return x >= plate.x && x < plate.x + plate.width && y >= plate.y && y < plate.y + plate.height
    }
    // Whether the pointer is on the head's plate, or on the label's chip
    // while that is all of it: the plot's crosshair gives way there
    // (PlotLayer's crosshairLevel).
    readonly property bool plateHovered: root.labelHovered || buttonsHover.hovered
    // Whether the buttons show with a viewer's controls, at once and on
    // their level alone (PlotPlate's revealedOutright): not a compact
    // head's, nor where Settings say never.
    readonly property bool buttonsWithControls: root.buttonsVisibility !== 0
        && root.revealedWithControls && !root.compact
    // Whether the buttons show by their own rule; the viewer's controls
    // hiding fades them through `controlsLevel` instead, on its curve.
    // Where they show with the controls, the pointer reveals nothing of
    // its own: the head in a viewer keeps the pane's reveal at rest, so
    // nothing of it runs as the head goes back to the pane.
    readonly property bool buttonsRevealed: root.buttonsVisibility === 2
        || (root.buttonsVisibility === 1
            && ((!root.buttonsWithControls && (root.laneHovered || buttonsHover.hovered))
                || root.focusInside || root.muted || root.soloed || root.sliderShown || root.menuOpen))
    // Whether the buttons' plate shows, by either way.
    readonly property bool buttonsShown: root.buttonsRevealed || root.buttonsWithControls
    // The buttons' size: compact, the small label's line and 5 px, 20 px
    // with the default font; otherwise the design's small tool button, or
    // in a viewer over the whole screen the title strip's (ViewerStrip's
    // buttonSize, 30 px), so the heads' plates are as tall as the corner's
    // plate opposite them (at 24 px they stood 6 px shorter, at one y). As
    // the strip's, they grow with the font only until they are as tall as
    // its title's line (grown with the font alone, at 24 pt they were 61 px
    // beside the strip's 52 px, in plates 69 px tall).
    readonly property real buttonSize: root.compact
        ? Math.max(16, Math.ceil(labelMetrics.height) + Math.round(root.uiPalette.fontScale)) + 4
        : root.textScale > 1 ? Math.max(Kirigami.Units.iconSizes.smallMedium,
              Math.min(root.uiPalette.scaledSize(Kirigami.Units.iconSizes.smallMedium),
                       Math.ceil(stripTitleMetrics.height) - 8)) + 8
        : root.uiPalette.toolButtonSize
    readonly property real glyphPointSize: (root.compact
        ? root.uiPalette.compactPointSize
        : root.uiPalette.smallPointSize) * root.textScale

    // The plate's, around and between its buttons, as on the mode switch,
    // so that a button's focus ring, 3 px out from it, keeps 1 px of the
    // plate outside it and clears the divider.
    readonly property int platePadding: root.levelAvailable && root.laneRoom < root.buttonSize + 10 ? 2 : 4
    // The label's chip: the widest label and the room beside it, and at
    // least a button's width, so a letter's chip is never taller than it
    // is wide.
    readonly property real labelWidth: Math.max(root.buttonSize, Math.ceil(root.widestLabel)
        + 2 * root.uiPalette.scaledSize(root.compact ? 4 : 6))
    // The chip, centred in the plate's height, and in from its left as far
    // as the plot layer puts it from the lane's top (`labelX`): as far as
    // from the plate's top where the plate is as far in from both edges.
    readonly property real labelY: Math.round((root.height - labelPlate.height) / 2)
    property real labelX: root.labelY
    // The label's cell, up to the divider: the chip with the room around it.
    readonly property real cellWidth: 2 * root.labelX + root.labelWidth
    readonly property real baseWidth: root.cellWidth + 1 + 3 * root.platePadding + 2 * root.buttonSize
    readonly property real collapsedWidth: root.baseWidth
        + (root.levelAvailable && !root.mixerActive ? root.buttonSize + root.platePadding : 0)
    readonly property real plateWidth: root.collapsedWidth
        + (root.sliderShown ? level.width + root.platePadding : 0)
        + (root.sliderShown && root.panAvailable ? pan.width + root.platePadding : 0)
    // The sizes from the font and the pane alone, at once, rather than as
    // the plate's row is laid out, for the plot's overlays to keep clear.
    implicitWidth: buttons.visible ? root.plateWidth : root.cellWidth
    implicitHeight: root.buttonSize + 2 * root.platePadding
    // What the head takes of its lane, from its own top left, with the
    // plates' 1 px edges. The plate counts while it can show, so that it
    // stays the same as it reveals and hides.
    readonly property rect occupiedBounds: buttons.visible
        ? Qt.rect(-1, root.plateShift - 1, root.plateWidth + 2, root.height + 2)
        : Qt.rect(root.labelX - 1, root.labelY - 1, root.labelWidth + 2, labelPlate.height + 2)
    width: implicitWidth
    height: implicitHeight

    // As a viewer's controls fade, the fade is in two parts, so Mute and
    // Solo are never bare on the plot: they fade over its first half on the
    // whole plate, and the backing goes back to the chip over its second,
    // once they are gone; coming back, the backing grows first and they
    // fade in on it. (On one level, the backing passed S while S was still
    // a third there, and S stood on the plot for some 80 ms.) Every lane's
    // head does so on the one curve, the first lane's too where its label
    // goes to another place at rest (`labelLevel`): its Mute and Solo,
    // fading over the whole level, stayed some 120 ms after the others'.
    readonly property real buttonsFadeLevel: Math.max(0, Math.min(1, 2 * root.controlsLevel - 1))
    readonly property real backingFadeLevel: Math.min(1, 2 * root.controlsLevel)
    // How far the backing has grown from the chip's place to the plate's:
    // with the plate's reveal, and with the second part of a viewer's
    // controls' fade, so that it goes back to the chip.
    readonly property real plateProgress: !buttons.visible ? 0 : buttons.shownLevel * root.backingFadeLevel
    readonly property real backingOpacity: root.shownFillLevel * labelPlate.opacity
    function _towardsPlate(chip, plate) {
        return chip + (plate - chip) * root.plateProgress
    }

    // The backing's edge, 1 px outside its fill, as PlotPlate draws one.
    Rectangle {
        objectName: "plotLaneBackingEdge"
        visible: root.backingOpacity > 0
        opacity: root.backingOpacity
        x: backingFill.x - 1
        y: backingFill.y - 1
        width: backingFill.width + 2
        height: backingFill.height + 2
        radius: backingFill.radius + 1
        color: "transparent"
        border.width: 1
        border.color: root.plotColors.plotPlateEdge
    }

    Rectangle {
        id: backingFill
        objectName: "plotLaneBackingFill"
        visible: root.backingOpacity > 0
        opacity: root.backingOpacity
        x: root._towardsPlate(root.labelX, 0)
        y: root._towardsPlate(root.labelY, root.plateShift)
        width: root._towardsPlate(root.labelWidth, root.plateWidth)
        height: root._towardsPlate(labelPlate.height, root.height)
        radius: root._towardsPlate(labelPlate.radius, buttons.radius)
        color: root.plotColors.plotPlate
    }

    FontMetrics {
        id: labelMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.glyphPointSize
        font.weight: Font.DemiBold
    }

    // The title strip's title's line, on the same type scale, which caps
    // the buttons over the whole screen as it caps the strip's.
    FontMetrics {
        id: stripTitleMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize * root.textScale
        font.weight: Font.DemiBold
    }

    Components.PlotPlate {
        id: labelPlate
        objectName: "plotLaneLabel"
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        text: root.label
        compact: root.compact
        textScale: root.textScale
        fadeLevel: root.labelLevel
        z: 1
        x: root.labelX
        y: root.labelY
        width: root.labelWidth
        height: Math.min(implicitHeight, root.laneRoom - 2)
        // On the head's backing, with no fill or edge of its own.
        bare: true
        glyphBacked: root.glyphCrossed
    }

    // A shortened level bar on the label remains visible after collapsing.
    Rectangle {
        visible: root.levelAvailable && root.attenuation > 0 && !root.sliderShown
        x: labelPlate.x + 3
        y: labelPlate.y + labelPlate.height - 3
        width: labelPlate.width - 6
        height: 2
        radius: 1
        color: ColorUtils.withAlpha(root.plotColors.plotText, 0.35)
        opacity: labelPlate.opacity
        z: 2
        Rectangle {
            height: parent.height
            width: parent.width * (1 - root.attenuation / 121)
            color: root.plotColors.plotText
            radius: 1
        }
    }

    Components.PlotPlate {
        id: buttons
        objectName: "plotLaneButtons"
        y: root.plateShift
        width: root.plateWidth
        height: root.height
        padding: root.platePadding
        contentSpacing: root.platePadding
        // The label's, whose hover stays the plot's under it: the plate's
        // own handler is the buttons'.
        leadingCell: root.cellWidth
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        visible: root.buttonsVisibility !== 0 && (root.controlsShown || root.controlsLevel > 0)
        // Nor once Mute and Solo have faded out, over the hide's second
        // half, while the backing goes back to the chip: gone from sight,
        // they still took a click, and muted or soloed a lane (#1014). They
        // take it again as the controls come back, and a key brings them.
        enabled: root.controlsShown || root.buttonsFadeLevel > 0
        revealed: root.buttonsRevealed
        revealedOutright: root.buttonsWithControls
        fadeLevel: root.buttonsFadeLevel
        // On the head's backing, with no fill or edge of its own.
        bare: true
        Accessible.name: I18n.i18nc("@label %1 is a channel", "Channel %1", root.label)

        HoverHandler {
            id: buttonsHover
        }
        // The handler's point changes at every frame of playback, with the
        // pointer at rest (#907).
        HoverPosition {
            handler: buttonsHover
            onScenePositionChanged: {
                if (root.pointerActivity) {
                    root.pointerActivity(scenePosition.x, scenePosition.y)
                }
            }
        }

        Components.PlotToolButton {
            id: muteButton
            plate: buttons
            quietAtRest: true
            objectName: "plotLaneMuteButton"
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            implicitWidth: root.buttonSize
            implicitHeight: root.buttonSize
            glyphPointSize: root.glyphPointSize
            glyphText: I18n.i18nc("@action:button one-letter abbreviation of mute", "M")
            text: I18n.i18nc("@action:button %1 is a channel", "Mute %1", root.channelName)
            toolTipBounds: root.toolTipBounds
            // Checked, the tooltip says what a press does now.
            toolTipText: root.muted
                ? I18n.i18nc("@info:tooltip %1 is a channel", "Unmute %1", root.channelName) : text
            // Checkable, so that assistive technology hears it is a toggle
            // and whether it is on (the accessible state's checkable alone,
            // set over a button that is not, was lost).
            // The lane's state is what it shows: a click's own toggle goes
            // back to it, which the click then changes.
            checkable: true
            checked: root.muted
            onToggled: muteButton.checked = Qt.binding(function() { return root.muted })
            Accessible.onPressAction: root.toggleMute()
            onClicked: root.toggleMute()
        }

        Components.PlotToolButton {
            id: soloButton
            plate: buttons
            quietAtRest: true
            objectName: "plotLaneSoloButton"
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            implicitWidth: root.buttonSize
            implicitHeight: root.buttonSize
            glyphPointSize: root.glyphPointSize
            glyphText: I18n.i18nc("@action:button one-letter abbreviation of solo", "S")
            text: I18n.i18nc("@action:button %1 is a channel", "Solo %1", root.channelName)
            toolTipBounds: root.toolTipBounds
            toolTipText: root.soloed
                ? I18n.i18nc("@info:tooltip %1 is a channel", "Unsolo %1", root.channelName) : text
            // Checkable, so that assistive technology hears it is a toggle
            // and whether it is on (the accessible state's checkable alone,
            // set over a button that is not, was lost).
            // The lane's state is what it shows: a click's own toggle goes
            // back to it, which the click then changes.
            checkable: true
            checked: root.soloed
            onToggled: soloButton.checked = Qt.binding(function() { return root.soloed })
            Accessible.onPressAction: root.toggleSolo()
            onClicked: root.toggleSolo()
        }

        Components.PlotToolButton {
            id: volumeButton
            objectName: "plotLaneVolumeButton"
            visible: root.levelAvailable && !root.mixerActive
            plate: buttons
            quietAtRest: true
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            implicitWidth: root.buttonSize
            implicitHeight: root.buttonSize
            icon.source: Qt.resolvedUrl("../assets/volume.svg")
            icon.width: Math.min(root.uiPalette.toolIconSize, root.buttonSize - 4)
            icon.height: Math.min(root.uiPalette.toolIconSize, root.buttonSize - 4)
            text: root.panAvailable
                ? I18n.i18nc("@action:button %1 is a channel", "Volume and Pan of %1", root.channelName)
                : I18n.i18nc("@action:button %1 is a channel", "Volume of %1", root.channelName)
            toolTipText: root.panAvailable
                ? I18n.i18nc("@info:tooltip channel volume and stereo pan", "%1 (%2, %3)", text, level.levelText, pan.levelText)
                : root.levelPinned
                ? I18n.i18nc("@info:tooltip", "Close the volume slider")
                : root.sliderShown ? I18n.i18nc("@info:tooltip", "Click to keep the volume slider open")
                : I18n.i18nc("@info:tooltip channel volume", "%1 (%2)", text, level.levelText)
            toolTipBounds: root.toolTipBounds
            checkable: true
            checked: root.levelPinned
            onToggled: checked = Qt.binding(() => root.levelPinned)
            onClicked: {
                reveal.stop()
                root.toggleLevel()
            }
            // Only a new entry arms the preview. Unpinning or dismissing it
            // with the pointer still on the speaker must leave it closed.
            onHoveredChanged: {
                if (hovered && !root.levelExpanded && root.levelFits)
                    reveal.restart()
                else
                    reveal.stop()
            }
            Timer {
                id: reveal
                interval: 200
                onTriggered: {
                    if (volumeButton.hovered && !volumeButton.down && volumeButton.visible
                            && root.controlsShown && root.levelFits && !root.levelExpanded)
                        root.previewLevel()
                }
            }
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                onClicked: mouse => root.openLevelMenu(volumeButton, Qt.point(mouse.x, mouse.y))
            }
        }

        Components.ChannelSlider {
            id: level
            visible: root.sliderShown
            opacity: visible ? 1 : 0
            Behavior on opacity {
                NumberAnimation { duration: Kirigami.Units.veryShortDuration }
            }
            width: root.panAvailable ? minimumWidth + root.extraSliderWidth
                : Math.max(0, Math.min(root.uiPalette.scaledSize(180), root.sliderRoom))
            height: root.buttonSize
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            channelName: root.channelName
            pointSize: root.glyphPointSize
            setting: root.attenuation
            levelSource: root.levelSource
            onAdjusted: attenuation => root.changeLevel(attenuation)
            onDismissed: {
                const button = root.mixerActive ? soloButton : volumeButton
                button.forceActiveFocus(Qt.TabFocusReason)
                root.dismissLevel()
            }
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                onClicked: mouse => root.openLevelMenu(level, Qt.point(mouse.x, mouse.y))
            }
        }

        Components.ChannelSlider {
            id: pan
            panning: true
            visible: root.panAvailable && root.sliderShown
            width: minimumWidth + root.extraSliderWidth
            height: root.buttonSize
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            channelName: root.channelName
            pointSize: root.glyphPointSize
            setting: root.panValue
            levelSource: root.levelSource
            onAdjusted: value => root.changePan(value)
            onDismissed: level.dismissed()
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                onClicked: mouse => root.openLevelMenu(pan, Qt.point(mouse.x, mouse.y))
            }
        }
    }
}
