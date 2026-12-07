// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "." as Components
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/KeyUtils.js" as KeyUtils
import "../logic/PlotSegment.js" as PlotSegment

// A flat 24 px tool button, larger with a larger font, or the size of the
// ViewerControls it is among (a title strip's are larger), on the window's
// chrome or view colour, such as the viewers' info and close buttons: a
// theme icon (`icon.name`), a symbolic mask of the app's own
// (`icon.source`), its text with `display: AbstractButton.TextOnly`, or
// the glyph with its text beside it in the words' colour with
// `AbstractButton.TextBesideIcon`, the glyph where it would be alone, the
// text `labelPointSize`. Its `text` is the tooltip and the accessible
// name; `toolTipText` replaces the tooltip. Among a viewer's controls, the
// tooltip stands below their plate or strip, 3 px clear of its edge (at the
// button's own edge, it ran 2 px over the plate's and the strip's hairline),
// and one shows at a time. Checked is
// the selection tint alone on the window's colours. Keyboard focus is a
// 2 px ring 1 px outside the button, so it never covers a checked edge.
// With `plotColors` (UiPalette's PlotColors), it takes its colours from the
// plot it sits on rather than the window, as on a viewer's title strip
// over the view, and checked is a fill of the plot's text colour (not an
// accent tint): on a dark plot the chosen segment's, 3.15:1 on the plate
// inside its quiet 1 px edge, so the album art's Image Details weighs what
// the visualization's chosen mode does (at 28 % and no edge it was 2.29:1,
// dimmer than the mode beside it, and 1.09:1 from a press); on a light one
// 32 %, with no outline, which is keyboard focus's alone.
// A checked toggle, which a click turns off, answers the pointer: on a dark
// plot its fill goes 2 % further while hovered, and its edge brightens to
// a hovered segment's outline, so its glyph stays 4.5:1 on the fill;
// pressed, its fill gives way to 30 % inside the edge, on the way to the
// unchecked button the release leaves. On a light plot its fill goes 6 %
// further while hovered and 14 % further while pressed. (At one fill it
// read as inert, though a click changed it.)
// A `segment` on a plot, one of a choice of which one is always chosen, as
// the visualization viewer's mode switch, is drawn as the main pane's mode
// switch draws one (PlotToolButton's `segment`, colours from PlotSegment):
// the chosen one a fill of the plot's text colour, 3.15:1 on a dark plate
// inside a quiet edge, 7:1 on a light one with its glyph in the plate's
// colour; the others' glyphs at 72 %, and under the pointer a 1 px outline,
// 4.5:1 on the plate, with the glyph at 85 %, fading in over shortDuration;
// whole while pressed. (As a checked toggle, an 18 % tint, the chosen mode
// was 1.4 to 1.6:1 on the plate and 1.14:1 from the hovered one.) It is a
// radio button to assistive technology, and choosing the chosen one again
// leaves it chosen.
ToolButton {
    id: root

    required property var uiPalette
    property var plotColors: null
    property string toolTipText: root.text
    // One of a choice on a plot, as the mode switch's buttons.
    property bool segment: false
    // On a plot, a faint 1 px edge at rest, kin to a plate's, for a button
    // that stands alone among text rather than on a plate or strip, as Copy
    // Path in the art's details (bare, it read as a stray glyph). The
    // hover's fill takes its place, as does a press's.
    property bool restingEdge: false
    readonly property color restingEdgeColor: root.plotColors
        ? ColorUtils.withAlpha(root.plotColors.plotPlateEdge, root.plotColors.plotPlateEdge.a * 0.6) : "transparent"
    readonly property bool _plotSegment: root.segment && root.plotColors !== null
    readonly property color baseTextColor: root.plotColors
        ? root.plotColors.plotText : root.uiPalette.text
    // A segment's colours on its plate, as the main pane's switch has them.
    readonly property bool lightPlate: root._plotSegment && PlotSegment.isLightPlate(root.plotColors)
    readonly property color plateColor: root.plotColors
        ? PlotSegment.plateColor(root.plotColors) : "transparent"
    readonly property color segmentFillColor: root._plotSegment
        ? PlotSegment.fillColor(root.plotColors) : "transparent"
    readonly property color segmentEdgeColor: root._segmentLook
        ? PlotSegment.edgeColor(root.plotColors) : "transparent"
    readonly property color segmentHoverEdgeColor: root._segmentLook
        ? PlotSegment.hoverEdgeColor(root.plotColors) : "transparent"
    // A segment's hover, 0 to 1 over shortDuration, OutCubic: its outline
    // and its glyph's brightening together. Not while chosen.
    property real segmentHoverProgress: root.hovered && !root.checked ? 1 : 0
    Behavior on segmentHoverProgress {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    property color glyphColor: root._plotSegment && root.checked && root.lightPlate
        ? root.plateColor : root.baseTextColor
    // A segment that is not the chosen one is quieter; whole while pressed.
    readonly property real glyphOpacity: !root._plotSegment || root.checked || root.down ? 1
        : PlotSegment.restGlyphOpacity
            + (PlotSegment.hoverGlyphOpacity - PlotSegment.restGlyphOpacity) * root.segmentHoverProgress
    // On a plot, hover is a wash of its text colour that reads on the
    // strip and the plates: 14 % on a dark one, some 1.4:1, and 12 % on a
    // light one, where the same tint steps more (at 6.5 %, 1.15:1 on a
    // 24 px target, it hardly showed). On the window's colours, its hover
    // tint, and pressed the text at 10 %.
    readonly property bool _plotIsDark: root.plotColors !== null
        && ColorUtils.colorLuma(root.plotColors.plotBg) < 0.45
    readonly property color hoverColor: root.plotColors
        ? ColorUtils.withAlpha(root.baseTextColor, root._plotIsDark ? 0.14 : 0.12)
        : root.uiPalette.hover
    // Held down on a plot, by the pointer or by Space, a button sinks in:
    // its fill steps back from the hover's to 8 % of the text colour (5 %
    // on a light plot, where the same tint steps more), a well darker than
    // the hover on a dark plot, inside a 1 px edge, 20 % more of it over
    // the fill (some 26 % in all on a dark plot), and its glyph,
    // whole and crisp, stands 1 px lower. A press is
    // then a shape of its own, which can read neither as the hover nor as
    // checked, whose fill is brighter than the hover's, nor as disabled.
    // (The hover's wash with the glyph dimmed to 55 % read as disabled;
    // shrunk to 88 % at 85 % ink, it blurred the glyph's 1 px strokes and a
    // pointer press barely showed; a fill between the hover and checked
    // read as either.) It shows on the press's first frame and goes with
    // the release, at once, so the glyph is never between whole pixels.
    // Not a segment's, whose press shows in its glyph alone, nor a checked
    // toggle's, whose fill gives way under its glyph (checkedPressedColor).
    readonly property color pressedColor: root.plotColors
        ? ColorUtils.withAlpha(root.baseTextColor, root._plotIsDark ? 0.08 : 0.05)
        : ColorUtils.withAlpha(root.baseTextColor, 0.10)
    readonly property color pressedEdgeColor: root.plotColors
        ? ColorUtils.withAlpha(root.baseTextColor, 0.20) : "transparent"
    readonly property bool _pressSinks: root.plotColors !== null && !root._plotSegment && !root.checked
    readonly property bool _sunk: root.down && root._pressSinks
    readonly property int _pressDrop: root._sunk ? 1 : 0
    // A toggle on a dark plot, which takes the chosen segment's checked
    // fill and edge.
    readonly property bool _darkToggle: root._plotIsDark && !root.segment
    readonly property bool _segmentLook: root._plotSegment || root._darkToggle
    readonly property color _segmentFill: root._segmentLook
        ? PlotSegment.fillColor(root.plotColors) : "transparent"
    // Whether a click turns it off: checked, and not one of a choice.
    readonly property bool _togglesOff: root.checked && !root.autoExclusive
    // On a plot, how much of its text colour the checked fill is: on a dark
    // plot the chosen segment's, 3.15:1 on the plate (some 38 %), and 32 %
    // on a light one, where the same tint steps less, some 2:1 on the strip
    // and 1.5:1 from the hover's fill, so the fill alone says checked (at
    // 18 % it was 1.14:1 from the hover, and a 1 px outline, which read as
    // keyboard focus, carried it). While the pointer is on a toggle that a
    // click turns off, 2 % more on a dark plot, where more would take its
    // glyph under 4.5:1, and its edge brightens; 6 % more on a light one.
    // Only that step fades, so a change of plot recolours it at once.
    readonly property real _checkedRest: root._darkToggle ? root._segmentFill.a
        : root._plotIsDark ? 0.28 : 0.32
    readonly property bool _checkedHovered: root._togglesOff && root.hovered
    property real _checkedHoverStep: root._checkedHovered ? (root._darkToggle ? 0.02 : 0.06) : 0
    readonly property real _checkedAmount: root._checkedRest + root._checkedHoverStep
    Behavior on _checkedHoverStep {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    // A dark toggle's edge, from the segment's quiet one at rest to a
    // hovered segment's outline under the pointer, on the fill's fade.
    property real _checkedEdgeHover: root._checkedHovered ? 1 : 0
    Behavior on _checkedEdgeHover {
        enabled: Kirigami.Units.shortDuration > 0
        NumberAnimation {
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }
    readonly property color checkedEdgeColor: root._darkToggle
        ? ColorUtils.mixColor(root.segmentEdgeColor, root.segmentHoverEdgeColor, root._checkedEdgeHover)
        : root.segmentEdgeColor
    readonly property color checkedColor: root.plotColors
        ? ColorUtils.withAlpha(root.plotColors.plotText, root._checkedAmount) : root.uiPalette.selection
    // A checked toggle while pressed, on a plot, from the press's first
    // frame (it showed no press at all): on a dark plot its fill gives way
    // to 30 %, inside its edge, toward the unchecked button the release
    // leaves (a step past the hover took the glyph under 4.5:1); on a light
    // one a step past its hovered fill.
    readonly property color checkedPressedColor: root.plotColors
        ? ColorUtils.withAlpha(root.plotColors.plotText, root._darkToggle ? 0.30 : root._checkedRest + 0.14)
        : root.pressedColor
    readonly property bool _checkedPressed: root.down && root._togglesOff
    // How far outside the button its focus ring reaches: 3 px, or what the
    // ViewerControls it is among say (ViewerControls' focusRingOutset).
    readonly property int focusRingOutset: root._controls ? root._controls.focusRingOutset : 3
    readonly property color focusRingColor: root.plotColors
        ? root.plotColors.plotFocusRing : root.uiPalette.focusRing
    // The ViewerControls it is among, whose size it takes, or null: the
    // viewer's own buttons are declared inside them, at any depth, such as
    // the mode switch's in its row.
    readonly property Item _controls: {
        for (let item = root.parent; item; item = item.parent) {
            if (item.viewerButtonSize !== undefined) {
                return item
            }
        }
        return null
    }
    readonly property int buttonSize: root._controls
        ? root._controls.viewerButtonSize : root.uiPalette.toolButtonSize
    readonly property int glyphSize: root._controls
        ? root._controls.viewerIconSize : root.uiPalette.toolIconSize
    property real labelPointSize: root.uiPalette.smallPointSize
    readonly property bool _besideIcon: root.display === AbstractButton.TextBesideIcon
    // Beside the glyph, the text starts 6 px after it and ends as far in
    // from the button's edge as the glyph starts from the other, so a
    // divider after it stands as far from the text as from the next
    // button's glyph (8 px in, the text stood 14 px from the issues'
    // divider and the next glyph 10 px).
    readonly property real _glyphInset: Math.round((root.buttonSize - root.icon.width) / 2)

    implicitWidth: root.display === AbstractButton.TextOnly
        ? Math.max(root.buttonSize, label.implicitWidth + 2 * 6)
        : root._besideIcon ? 2 * root._glyphInset + root.icon.width + 6 + Math.ceil(label.implicitWidth)
        : root.buttonSize
    implicitHeight: root.buttonSize
    padding: 0
    flat: true
    hoverEnabled: true
    display: AbstractButton.IconOnly
    icon.width: root.glyphSize
    icon.height: root.glyphSize
    // A press takes the focus too, for the mouse: a button the keyboard
    // focused before lets it go, and with it its ring (with Tab focus
    // alone, Close kept its ring while the pointer pressed Info).
    focusPolicy: Qt.StrongFocus

    // A segment checks as a radio button does; its owner binds `checked`
    // to what is chosen and chooses on a click.
    checkable: root.segment
    autoExclusive: root.segment
    Accessible.name: root.text
    Accessible.role: root.segment ? Accessible.RadioButton : Accessible.Button
    Accessible.checkable: root.checkable
    Accessible.checked: root.checked

    // The focus ring reaches into the gap to the next button.
    z: root.visualFocus ? 1 : 0

    // Space presses the button the keyboard focused rather than playing or
    // pausing; one a click focused leaves it to the shortcut, as it did
    // before a click took the focus. Keys with modifiers stay the
    // shortcuts'.
    Keys.onShortcutOverride: function(event) {
        event.accepted = root.focusReason !== Qt.MouseFocusReason && KeyUtils.isPlainSpace(event)
    }

    // How far below the button the outer edge of what it sits on is: the
    // ViewerControls' plate or strip (their `edgeBelow`), none elsewhere.
    readonly property real _edgeBelow: root._controls && root._controls.edgeBelow !== undefined
        ? root._controls.edgeBelow : 0

    onHoveredChanged: {
        if (!root._controls) {
            return
        }
        if (root.hovered) {
            root._controls.hoveredButton = root
        } else if (root._controls.hoveredButton === root) {
            root._controls.hoveredButton = null
        }
    }
    Component.onDestruction: {
        if (root._controls && root._controls.hoveredButton === root) {
            root._controls.hoveredButton = null
        }
    }

    Components.PlainToolTip {
        id: toolTip
        objectName: "viewerToolButtonToolTip"
        message: root.toolTipText
        // One at a time among the controls: the pointer's over the focus's.
        // Not while the button is held, by the pointer or by Space: it
        // covered what the press was about to change.
        visible: (root.hovered || (root.visualFocus
                && (!root._controls || root._controls.hoveredButton === null)))
            && !root.down && root.toolTipText.length > 0
        delay: Kirigami.Units.toolTipDelay
        // Among the controls, below them, the style's 3 px past the plate's
        // or strip's edge rather than the button's; elsewhere, where the
        // style puts it.
        y: root._controls ? root.height + root._edgeBelow + 3 : -toolTip.implicitHeight - 3
        // On a dark plot, such as the media surfaces, in its dark colours in
        // a light theme too, as the footer's buttons there are, among the
        // viewer's controls or not, as Copy Path in the art's details (a
        // white tooltip flashed over the art, the spectrogram and the dark
        // details); elsewhere, the style's.
        Kirigami.Theme.colorSet: root._plotIsDark
                || root.Kirigami.Theme.colorSet === Kirigami.Theme.Complementary
            ? Kirigami.Theme.Complementary : Kirigami.Theme.Tooltip
    }

    contentItem: Item {
        Kirigami.Icon {
            id: glyph
            objectName: "viewerToolButtonIcon"
            x: root._besideIcon ? root._glyphInset : Math.round((parent.width - width) / 2)
            y: Math.round((parent.height - height) / 2) + root._pressDrop
            width: root.icon.width
            height: root.icon.height
            visible: root.display !== AbstractButton.TextOnly
            // A theme icon by name, or the app's own glyph by its URL.
            source: root.icon.name.length > 0 ? root.icon.name : root.icon.source
            // Pixel-snapped at the sizes the themes draw for small buttons,
            // 16 and 22 px; any other size, as with a larger font, drawn from
            // the vector at the button's size (snapped down to 16, 22 or
            // 32 px, the theme's glyphs, such as Close, stood smaller than
            // the app's own beside them, and small in their buttons).
            roundToIconSize: root.icon.width === Kirigami.Units.iconSizes.small
                || root.icon.width === Kirigami.Units.iconSizes.smallMedium
            color: root.glyphColor
            opacity: root.glyphOpacity
            isMask: true
        }

        Label {
            id: label
            objectName: "viewerToolButtonLabel"
            x: root._besideIcon ? glyph.x + glyph.width + 6 : Math.round((parent.width - width) / 2)
            // Sunk with the glyph where it stands for one.
            y: Math.round((parent.height - height) / 2)
                + (root.display === AbstractButton.TextOnly ? root._pressDrop : 0)
            visible: root.display === AbstractButton.TextOnly || root._besideIcon
            textFormat: Text.PlainText
            text: root.text
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root._besideIcon ? root.labelPointSize : root.uiPalette.smallPointSize
            color: root._besideIcon ? root.baseTextColor : root.glyphColor
            Accessible.ignored: true
        }
    }

    background: Item {
        // Only the hover fades. It steps aside while the button is down,
        // so the pressed fill shows alone and whole from the first frame,
        // from the keyboard as from the pointer; on a plot, a pressed
        // checked toggle's fill takes the checked fill's place, inside its
        // edge.
        Rectangle {
            id: hoverFill
            objectName: "viewerToolButtonHover"
            anchors.fill: parent
            radius: 3
            color: root.hoverColor
            opacity: root.hovered && !root.checked ? 1 : 0
            // Checked on a dark plot, it goes at once: fading under the
            // checked fill, it took the glyph under 4.5:1 for a moment.
            visible: opacity > 0 && !root.down && !root._plotSegment && !(root.checked && root._darkToggle)

            Behavior on opacity {
                enabled: Kirigami.Units.shortDuration > 0
                NumberAnimation {
                    duration: Kirigami.Units.shortDuration
                    easing.type: Easing.OutCubic
                }
            }
        }

        // A lone button's resting edge: the plates' edge colour at 60 %,
        // fading as the hover's fill comes in.
        Rectangle {
            objectName: "viewerToolButtonRestingEdge"
            anchors.fill: parent
            radius: 3
            visible: root.restingEdge && root.plotColors !== null && !root.down && !root.checked
                && opacity > 0
            opacity: 1 - hoverFill.opacity
            color: "transparent"
            border.width: 1
            border.color: root.restingEdgeColor
        }

        // A segment's hover: an outline on the button's bounds and corners,
        // never the chosen one's filled shape.
        Rectangle {
            objectName: "viewerToolButtonHoverEdge"
            anchors.fill: parent
            radius: 3
            color: "transparent"
            border.width: 1
            border.color: root.segmentHoverEdgeColor
            opacity: root.segmentHoverProgress
            visible: root._plotSegment && !root.checked && opacity > 0
        }

        // Checked: the fill, and on a plot a segment's edge, which a toggle
        // on a dark one has too; never an outline like the focus ring's.
        Rectangle {
            objectName: "viewerToolButtonChecked"
            anchors.fill: parent
            radius: 3
            visible: root.checked && !(root._checkedPressed && root.plotColors !== null)
            color: root._plotSegment ? root.segmentFillColor : root.checkedColor
        }

        // Pressed: on a plot the sunk fill and its edge, under the lowered
        // glyph; a segment shows its press by its glyph alone, as the main
        // pane's does.
        Rectangle {
            objectName: "viewerToolButtonPressed"
            anchors.fill: parent
            radius: 3
            visible: root.down && (!root.checked || root._togglesOff) && !root._plotSegment
            color: root.checked && root.plotColors !== null ? root.checkedPressedColor : root.pressedColor
        }

        Rectangle {
            objectName: "viewerToolButtonPressedEdge"
            anchors.fill: parent
            radius: 3
            visible: root._sunk
            color: "transparent"
            border.width: 1
            border.color: root.pressedEdgeColor
        }

        Rectangle {
            objectName: "viewerToolButtonCheckedEdge"
            anchors.fill: parent
            radius: 3
            visible: root.checked && root._segmentLook
            color: "transparent"
            border.width: 1
            border.color: root.checkedEdgeColor
        }

        // Outside the button, past a 1 px gap of what it sits on (on the
        // title strip, on its edge), its corners round the button's.
        Rectangle {
            objectName: "viewerToolButtonFocusRing"
            anchors.fill: parent
            anchors.margins: -root.focusRingOutset
            radius: 3 + root.focusRingOutset
            visible: root.visualFocus
            color: "transparent"
            border.width: 2
            border.color: root.focusRingColor
        }
    }
}
