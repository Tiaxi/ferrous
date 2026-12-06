// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "." as Components
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/KeyUtils.js" as KeyUtils

// A 24 px tool button on a PlotPlate, larger with a larger font: a theme
// icon (`icon.name`) or a symbolic mask of the app's own (`icon.source`),
// or short text such as the M and S of a lane. Its `text` is the tooltip and the
// accessible name. Checked is a solid fill with the glyph in the plot's
// checked glyph colour: a state that is on, as a lane's Mute. Off, a
// `quietAtRest` one's glyph is in the secondary text colour.
//
// A `segment`, one of a plate's choices of which one is always checked,
// as the visualization's mode switch, shows the chosen one as a neutral
// plate instead (the accent's solid blue read as keyboard focus, and as
// the loudest thing on the plot): the plot's text colour over the plate,
// 3:1 on a dark one, which carries the choice, inside a quiet 1 px
// highlight a step lighter than the fill, with its glyph in the text
// colour whole; on a light plate the plot's dark text, 7:1, its own edge,
// with its glyph in the plate's colour whole. The others' glyphs are at
// 72 %, whole only while pressed.
// Under the pointer one of the others is drawn as a different shape from
// the chosen one: a 1 px outline on the button's own bounds and corners,
// 3 px clear of a 16 px glyph, the text colour 4.5:1 on the plate in both
// themes (at 3.15:1 on the dark plates it read as a faint edge beside the
// light one's), and its glyph at 85 %, the
// two fading in and out together over shortDuration, OutCubic. A wash
// gave the hovered one the chosen one's filled silhouette, so for the whole
// hover both read as chosen (2:1 apart; 14 % on 18 % was 1.14:1), and a
// fainter one told the target only by the glyph's brightening. Inset 2 px,
// the outline read as a smaller box than the chosen one, 1 px from the
// glyph. The accent is left to the focus ring. A segment is a
// checkable, auto-exclusive button, so it is a radio button to assistive
// technology, checkable and checked as chosen (as a plain button it told
// of its checked state changing but not that it could be checked), and
// choosing the chosen one again leaves it chosen.
//
// Keyboard focus is a separate 2 px ring 1 px outside the button, with a
// 1 px gap in the plate's colour, so it reads on the plate and around a
// checked fill alike; both show together.
//
// Its tooltip, which says `toolTipText` (its name by default), stands
// below its `plate`, the style's gap clear of the plate's 1 px outer edge
// (beside the button alone, it ran over the edge), or above it where below
// would leave `toolTipBounds`, the pane: a plate in the top row then keeps
// its tooltip in the pane, not over the queue's last row above it, and
// one in the lowest lane keeps its own clear of the status bar.
ToolButton {
    id: root

    required property var plotColors
    required property var uiPalette
    // The text drawn instead of an icon, such as "M"; `text` stays the name.
    property string glyphText: ""
    // Its glyph text's size; a short lane's buttons take the compact one.
    property real glyphPointSize: root.uiPalette.smallPointSize
    // One of a plate's choices rather than a state that is on or off.
    property bool segment: false
    // A toggle beside a label on its plate, as a lane's M and S beside the
    // channel's letter: off, its glyph is in the plot's secondary text
    // colour, the text colour as the pointer comes over it and while
    // pressed, so the label reads as the label and the buttons as buttons
    // (in one ink, "L M S" read as three letters of a row).
    property bool quietAtRest: false
    // The PlotPlate it sits on, in whose row it is.
    property Item plate: null
    // How far above the button the plate's outer edge is: its place in the
    // plate's row, the row's in the plate, and the 1 px edge outside it.
    readonly property real plateEdgeAbove: root.plate && root.parent && root.parent.parent === root.plate
        ? root.y + root.parent.y + 1 : 0
    // How far below the button the plate's outer edge is.
    readonly property real plateEdgeBelow: root.plate && root.parent && root.parent.parent === root.plate
        ? root.plate.height - root.parent.y - root.y - root.height + 1 : 0
    // What the tooltip says: the name, or for a toggle that is on, what a
    // press does (a muted lane's Mute says "Unmute R"); the accessible name
    // stays `text`, with its checked state.
    property string toolTipText: root.text
    // The item the tooltip keeps inside, the plot's pane; none, above.
    property Item toolTipBounds: null
    // Whether the tooltip shows below the plate: where it fits there, from
    // where the plate's outer edge is in `toolTipBounds`, which the plate's
    // and its parents' places follow, so it changes as the pane resizes
    // with the tooltip open.
    readonly property bool toolTipBelow: {
        const bounds = root.toolTipBounds
        if (!bounds || !root.plate)
            return false
        let edge = root.plate.height + 1
        for (let item = root.plate; item && item !== bounds; item = item.parent)
            edge += item.y
        return edge + 3 + toolTip.implicitHeight <= bounds.height
    }
    // Whether the pointer is on another button of its row: that one's
    // tooltip shows rather than this one's for the keyboard's focus, as
    // one tooltip at a time did (two overlapped over the plate).
    readonly property bool anotherHovered: {
        const row = root.parent ? root.parent.children : []
        for (let i = 0; i < row.length; ++i) {
            if (row[i] !== root && row[i].plateEdgeAbove !== undefined && row[i].hovered)
                return true
        }
        return false
    }
    // The plate under the button, opaque.
    readonly property color plateColor: Qt.tint(root.plotColors.plotBg, root.plotColors.plotPlate)
    // The least opacity of the plot's text colour, from `least` up in whole
    // percent, whose tint on the plate is `ratio` on `over`, itself drawn
    // on the plate.
    function _tintFor(least, over, ratio) {
        for (let percent = Math.round(least * 100); percent < 100; ++percent) {
            const tint = ColorUtils.drawnOver(ColorUtils.withAlpha(root.plotColors.plotText, percent / 100),
                                              root.plateColor)
            if (ColorUtils.contrastRatio(tint, over) >= ratio)
                return percent / 100
        }
        return 1
    }
    // The chosen one's fill: on a dark plate 3:1 on the plate, so the choice reads by its fill and not by its edge
    // alone (at 2:1 on the plate it was carried by the edge, beside the
    // lanes' solid M and S). It aims at 3.15:1 on the plate as reckoned
    // here: the spectrogram's plate is translucent, a step lighter over the
    // plot than over its floor, and a fill 3:1 on the floor's plate came to
    // 2.98:1 over the plot. On a light plate the other way round: the plot's
    // dark text, 7:1 on the plate, with its glyph in the
    // plate's colour, 7:1 on it, which reads at a glance (a mid-grey fill
    // under a dark glyph, 2.6:1 on the plate, read as a muddy box; fuller,
    // it took the dark glyph's thin strokes under 4.5:1; at 4.5:1 inverted
    // it was still a grey box).
    readonly property bool lightPlate: ColorUtils.relativeLuminance(root.plateColor) > 0.5
    readonly property real segmentFillOpacity: root.lightPlate
        ? root._tintFor(0.24, root.plateColor, 7)
        : root._tintFor(0.24, root.plateColor, 3.15)
    readonly property real segmentRestOpacity: 0.72
    readonly property real segmentHoverGlyphOpacity: 0.85
    // The hovered segment's outline: the plot's text over the plate, the
    // least in whole percent 4.5:1 on it, on a dark plate as on a light
    // one, where it is halfway to the chosen fill's 7:1. A 1 px line at
    // 3:1 is a faint grey: at 3.15:1, the dark chosen fill's step, the
    // dark plates' hover read well under the light one's. It stays an
    // outline, so it differs from the chosen fill by shape.
    readonly property color segmentHoverEdgeColor: ColorUtils.drawnOver(
        ColorUtils.withAlpha(root.plotColors.plotText, root._tintFor(0.01, root.plateColor, 4.5)),
        root.plateColor)
    // The pointer's reveal, 0 to 1 over shortDuration, OutCubic: a
    // button's wash, and a segment's outline and its glyph's brightening
    // together. Not while checked: a chosen one shows its fill alone.
    property real hoverProgress: root.hovered && !root.checked ? 1 : 0
    Behavior on hoverProgress {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    // The chosen segment's edge. On a dark plate the fill, 3:1 on it,
    // carries the choice, so the edge is a quiet highlight on it: the
    // plot's text over the fill, the least in whole percent that is
    // 1.25:1 on it (an edge 3:1 on the fill as well came to a near-white
    // 10:1 wire box on the plate, and with the focus ring a stack of three
    // rings). On a light plate the fill is its own edge.
    readonly property color segmentEdgeColor: {
        const fill = ColorUtils.drawnOver(root.checkedColor, root.plateColor)
        if (root.lightPlate)
            return fill
        for (let percent = 1; percent < 100; ++percent) {
            const edge = ColorUtils.drawnOver(ColorUtils.withAlpha(root.plotColors.plotText, percent / 100), fill)
            if (ColorUtils.contrastRatio(edge, fill) >= 1.25)
                return edge
        }
        return root.plotColors.plotText
    }
    // The pointer's wash on a button, which checked turns into a solid
    // fill; a segment has its outline instead.
    readonly property color hoverColor: Qt.rgba(root.plotColors.plotText.r, root.plotColors.plotText.g,
                                                root.plotColors.plotText.b, 0.12)
    // A quiet toggle's glyph while off: from the secondary text colour to
    // the text colour with the pointer's reveal, the text colour while
    // pressed.
    readonly property color quietGlyphColor: {
        const from = root.plotColors.plotTextSecondary
        const to = root.plotColors.plotText
        const level = root.down ? 1 : root.hoverProgress
        return Qt.rgba(from.r + (to.r - from.r) * level, from.g + (to.g - from.g) * level,
                       from.b + (to.b - from.b) * level, from.a + (to.a - from.a) * level)
    }
    readonly property color glyphColor: root.segment
        ? (root.checked && root.lightPlate ? root.plateColor : root.plotColors.plotText)
        : (root.checked ? root.plotColors.checkedGlyph
           : root.quietAtRest ? root.quietGlyphColor : root.plotColors.plotText)
    // A segment that is not the chosen one is quieter, with the keyboard's
    // focus too, which the focus ring shows, and a little less so under
    // the pointer, as its outline shows; whole only while pressed.
    readonly property real glyphOpacity: !root.segment || root.checked || root.down ? 1
        : root.segmentRestOpacity + (root.segmentHoverGlyphOpacity - root.segmentRestOpacity) * root.hoverProgress
    readonly property color checkedColor: root.segment
        ? Qt.rgba(root.plotColors.plotText.r, root.plotColors.plotText.g,
                  root.plotColors.plotText.b, root.segmentFillOpacity)
        : root.plotColors.checkedFill

    implicitWidth: root.uiPalette.toolButtonSize
    implicitHeight: root.uiPalette.toolButtonSize
    padding: 0
    flat: true
    // The hover tint, whatever the platform's hover effects.
    hoverEnabled: true
    display: AbstractButton.IconOnly
    icon.width: root.uiPalette.toolIconSize
    icon.height: root.uiPalette.toolIconSize
    icon.color: root.glyphColor
    focusPolicy: Qt.TabFocus
    // The focus ring reaches into the plate's gap to the next button.
    z: root.visualFocus ? 1 : 0

    // A segment checks as a radio button does; its owner binds `checked`
    // to what is chosen and chooses on a click.
    checkable: root.segment
    autoExclusive: root.segment
    Accessible.name: root.text
    // Qt's own roles otherwise: a toggle is a check box.
    Accessible.role: root.segment ? Accessible.RadioButton
        : (root.checkable ? Accessible.CheckBox : Accessible.Button)
    Accessible.checkable: root.checkable
    Accessible.checked: root.checked

    // Space presses the focused button rather than playing or pausing; keys
    // with modifiers stay the shortcuts'.
    Keys.onShortcutOverride: function(event) {
        event.accepted = KeyUtils.isPlainSpace(event)
    }

    Components.PlainToolTip {
        id: toolTip
        objectName: "plotToolButtonToolTip"
        message: root.toolTipText
        visible: (root.hovered || (root.visualFocus && !root.anotherHovered)) && root.toolTipText.length > 0
        delay: Kirigami.Units.toolTipDelay
        // The style's 3 px past the plate's edge rather than the button's.
        y: root.toolTipBelow ? root.height + root.plateEdgeBelow + 3
                             : -toolTip.implicitHeight - 3 - root.plateEdgeAbove
    }

    contentItem: Item {
        Kirigami.Icon {
            objectName: "plotToolButtonIcon"
            anchors.centerIn: parent
            width: root.icon.width
            height: root.icon.height
            visible: root.glyphText.length === 0
            source: root.icon.name.length > 0 ? root.icon.name : root.icon.source
            color: root.glyphColor
            opacity: root.glyphOpacity
            isMask: true
        }

        // Drawn as curves, with grey antialiasing, as the plate's label is
        // (PlotPlate).
        Label {
            objectName: "plotToolButtonGlyph"
            anchors.centerIn: parent
            visible: root.glyphText.length > 0
            renderType: Text.CurveRendering
            textFormat: Text.PlainText
            text: root.glyphText
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.glyphPointSize
            font.weight: Font.DemiBold
            color: root.glyphColor
            opacity: root.glyphOpacity
            Accessible.ignored: true
        }
    }

    background: Item {
        Rectangle {
            objectName: "plotToolButtonHover"
            anchors.fill: parent
            radius: 3
            color: root.hoverColor
            opacity: root.hoverProgress
            visible: !root.segment && opacity > 0
        }

        // A segment's hover: an outline, not a fill, so it never takes the
        // chosen one's silhouette; on the button's bounds and corners, as
        // the chosen fill is.
        Rectangle {
            objectName: "plotToolButtonHoverEdge"
            anchors.fill: parent
            radius: 3
            color: "transparent"
            border.width: 1
            border.color: root.segmentHoverEdgeColor
            opacity: root.hoverProgress
            visible: root.segment && !root.checked && opacity > 0
        }

        Rectangle {
            objectName: "plotToolButtonChecked"
            anchors.fill: parent
            radius: 3
            visible: root.checked
            color: root.checkedColor
        }

        // A chosen segment's 1 px edge, inside it, over its neutral fill:
        // a quiet highlight on a dark plate, the fill itself on a light one.
        // The focus ring stays outside, 2 px and in the accent.
        Rectangle {
            objectName: "plotToolButtonCheckedEdge"
            anchors.fill: parent
            radius: 3
            visible: root.checked && root.segment
            color: "transparent"
            border.width: 1
            border.color: root.segmentEdgeColor
        }

        // The gap between the button and its focus ring: the plate, opaque.
        Rectangle {
            objectName: "plotToolButtonFocusGap"
            anchors.fill: parent
            anchors.margins: -1
            radius: 4
            visible: root.visualFocus
            color: "transparent"
            border.width: 1
            border.color: Qt.tint(root.plotColors.plotBg, root.plotColors.plotPlate)
        }

        Rectangle {
            objectName: "plotToolButtonFocusRing"
            anchors.fill: parent
            anchors.margins: -3
            radius: 6
            visible: root.visualFocus
            color: "transparent"
            border.width: 2
            border.color: root.plotColors.plotFocusRing
        }
    }
}
