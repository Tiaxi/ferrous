// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami

// A plate on a visualization, in the plot's own colours (UiPalette's
// PlotColors) with a 1 px edge outside it. With `text`, it is a lane label;
// otherwise it holds the items declared inside it, such as PlotToolButtons,
// 2 px apart with 2 px around them, or `contentSpacing` apart with
// `padding` around them. A plate that is not `revealed` fades
// out but keeps its place and its Tab stops, so the keyboard can reveal it.
// A `compact` label, for a short lane, is 16 px tall with 11 px text, both
// larger with a larger font, rather than 20 px with 12 px text. A larger
// font's label is its capitals and the room around them tall (from the
// text's line, a letter at 24 pt stood on a plate 28 by 48 px), and never
// shorter than the text's line, which its box holds (over the whole screen
// at 24 pt, the capitals' room was 3 px short of it).
Item {
    id: root

    required property var plotColors
    required property var uiPalette
    property string text: ""
    readonly property bool isLabel: root.text.length > 0
    property bool compact: false
    // How much larger than the window's its label's text is: the type scale
    // of a viewer over the whole screen (UiPalette.fullscreenTextScale),
    // whose plot's text is on its strip's scale; 1 elsewhere.
    property real textScale: 1
    readonly property real labelPointSize: (root.compact ? root.uiPalette.compactPointSize
                                                          : root.uiPalette.smallPointSize) * root.textScale
    // The smallest the plate is either way: a label's height, and the
    // narrowest it is.
    readonly property real minimumSize: root.compact ? 16 : 20
    // A label's height, from the font alone.
    readonly property real labelHeight: Math.max(root.minimumSize, Math.ceil(capitalMetrics.tightBoundingRect.height)
        + 2 * Math.round((root.compact ? 3 : 4) * root.uiPalette.fontScale), Math.ceil(lineMetrics.height))
    property real padding: 2
    property real horizontalPadding: root.isLabel ? (root.compact ? 4 : 6) : root.padding
    property real verticalPadding: root.isLabel ? 0 : root.padding
    property real contentSpacing: 2
    property real radius: root.isLabel ? 3 : 4
    // Whether presses, clicks and double-clicks on the plate, between its
    // buttons too, stay on it rather than reach the view under it.
    property bool takesPointer: false
    // Without a fill and an edge of its own, on a plate it shares with
    // other controls, such as the windowed viewer's corner.
    property bool bare: false
    property bool revealed: true
    // A level the plate fades with besides its own reveal, such as a
    // viewer's controls as they hide: from 1 to 0.
    property real fadeLevel: 1
    default property alias contentData: content.data
    // A cell at the plate's start for what lies over it, such as a lane's
    // label, set off by a 1 px divider, 6 px in from the plate's edges as
    // the viewers' are: the plate's items come after it. It is none of
    // theirs, so it takes no pointer and no hover from the view under it.
    property real leadingCell: 0
    // How much of the plate's own fill and edge shows under its content:
    // none of a label's on a plate it shares (PlotLaneHead).
    property real backgroundLevel: 1
    // How far the plate is revealed, from 0 to 1, as it fades in or out.
    property real revealLevel: root.revealed ? 1 : 0
    // Shown whatever `revealed` says, with no fade of its own, such as a
    // viewer's lane heads, which show and hide on its controls' level
    // (`fadeLevel`) alone: the plate goes in and out of a viewer, where it
    // shows this way, without its reveal running (it ran as the viewer
    // opened, and under the closing viewer the pane's heads shrank from
    // their plates to their labels).
    property bool revealedOutright: false
    // How much of the plate shows by its reveal.
    readonly property real shownLevel: root.revealedOutright ? 1 : root.revealLevel
    // A label's own backing, right behind its letters: the plate's colour,
    // opaque, glyphBackingMargin around the letters' box, from the top of
    // the capitals to the baseline, inside the plate, with square corners
    // (through a rounded one, a pixel of the playhead showed at the box's
    // first column). It shows while what
    // is under the plate would cross the letters, as the playhead does
    // (PlotLaneHead's glyphCrossed): through the plate's own fill, which is
    // translucent, the playhead's line ran through the channel's letter.
    property bool glyphBacked: false
    readonly property int glyphBackingMargin: 2
    // The backing's box in the plate, also while it does not show: as wide
    // as the text and as tall as its capitals, with the margin, and never
    // past the plate.
    readonly property rect glyphBackingRect: {
        if (!root.isLabel)
            return Qt.rect(0, 0, 0, 0)
        // Read the font, for the box to follow it.
        lineMetrics.font
        const width = Math.min(root.width, Math.ceil(lineMetrics.advanceWidth(root.text)) + 2 * root.glyphBackingMargin)
        const capitals = Math.ceil(capitalMetrics.tightBoundingRect.height)
        const height = Math.min(root.height, capitals + 2 * root.glyphBackingMargin)
        // The text's line is centred in the plate; its capitals stand on
        // the baseline.
        const baseline = (root.height - lineMetrics.height) / 2 + lineMetrics.ascent
        const top = Math.max(0, Math.min(root.height - height, Math.round(baseline - capitals) - root.glyphBackingMargin))
        return Qt.rect(Math.round((root.width - width) / 2), top, width, height)
    }

    // In whole pixels: a plate anchored at its right, such as the zoom's,
    // had its left edge split across two pixel columns at most widths of
    // its text ("Zoom 2,274%" at x 1413.5, H22).
    implicitWidth: Math.ceil(Math.max(root.minimumSize, content.implicitWidth + 2 * root.horizontalPadding))
    implicitHeight: root.isLabel ? root.labelHeight
        : Math.max(root.minimumSize, content.implicitHeight + 2 * root.verticalPadding)

    opacity: root.shownLevel * root.fadeLevel

    // How far into its fade, in ms, the next change of `revealed` starts:
    // a frame for a change that comes with a cut in what the plate lies
    // over, set just before the change and back to 0 after it. Qt shows an
    // animation's first step only in the frame after the one that shows
    // what started it, so the corner's row stood whole over the plot's
    // view following the playhead again, for a frame after F and for two
    // or three after a click on the seek bar. From the lead on, the fade
    // is the same OutCubic curve over the rest of shortDuration: the tail
    // of OutCubic, scaled to its own time and range, is OutCubic again.
    property real revealLead: 0

    // Kirigami's durations are 0 with animations turned off. While the
    // plate fades with `fadeLevel`, such as a viewer's controls coming back
    // with the pointer on the view, its own reveal follows at once: the
    // plate, its fill and its glyphs, come in on that one level rather than
    // on two curves, one after the other.
    // Nor while it is shown outright, so no reveal of its own is left
    // running for when it is not.
    Behavior on revealLevel {
        enabled: Kirigami.Units.shortDuration > 0 && root.fadeLevel >= 1 && !root.revealedOutright
        // Qt tells the new value here before the fade starts, which is set
        // from where the level is now.
        onTargetValueChanged: {
            const duration = Kirigami.Units.shortDuration
            const lead = Math.round(Math.max(0, Math.min(root.revealLead, duration - 1)))
            const from = root.revealLevel
            revealMotion.from = from + (targetValue - from) * (1 - Math.pow(1 - lead / duration, 3))
            revealMotion.duration = duration - lead
        }
        NumberAnimation {
            id: revealMotion
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
        }
    }

    Accessible.role: root.isLabel ? Accessible.StaticText : Accessible.Grouping
    Accessible.name: root.text

    // Outside the plate: a border drawn inside a rectangle 1 px larger.
    Rectangle {
        objectName: "plotPlateEdge"
        visible: !root.bare
        opacity: root.backgroundLevel
        x: -1
        y: -1
        width: parent.width + 2
        height: parent.height + 2
        radius: root.radius + 1
        color: "transparent"
        border.width: 1
        border.color: root.plotColors.plotPlateEdge
    }

    Rectangle {
        objectName: "plotPlateFill"
        visible: !root.bare
        opacity: root.backgroundLevel
        anchors.fill: parent
        radius: root.radius
        color: root.plotColors.plotPlate
    }

    Rectangle {
        objectName: "plotPlateGlyphBacking"
        visible: root.isLabel && root.glyphBacked
        x: root.glyphBackingRect.x
        y: root.glyphBackingRect.y
        width: root.glyphBackingRect.width
        height: root.glyphBackingRect.height
        color: Qt.tint(Qt.rgba(root.plotColors.plotBg.r, root.plotColors.plotBg.g, root.plotColors.plotBg.b, 1),
                       root.plotColors.plotPlate)
    }

    Rectangle {
        objectName: "plotPlateDivider"
        visible: root.leadingCell > 0
        x: root.leadingCell
        y: 6
        width: 1
        height: Math.max(0, parent.height - 2 * y)
        color: root.plotColors.plotPlateEdge
    }

    MouseArea {
        objectName: "plotPlatePointerArea"
        anchors.fill: parent
        anchors.margins: -1
        enabled: root.takesPointer
        visible: root.takesPointer
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
        // Taken, so a double-click on the plate never reaches the view's.
        onDoubleClicked: function(mouse) { mouse.accepted = true }
    }

    TextMetrics {
        id: capitalMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.labelPointSize
        font.weight: Font.DemiBold
        text: "E"
    }

    FontMetrics {
        id: lineMetrics
        font: capitalMetrics.font
    }

    Row {
        id: content
        anchors.centerIn: parent
        // After a leading cell and its divider, to the pixel: centring
        // rounds the plate's half up, so the cell's is rounded down.
        anchors.horizontalCenterOffset: root.leadingCell > 0 ? Math.floor((root.leadingCell + 1) / 2) : 0
        spacing: root.contentSpacing

        // Text, not a Label: the desktop style's Label has a hover handler,
        // which would take the hover from the view under the plate. Its
        // letters are drawn as curves, with grey antialiasing (the
        // platform's subpixel antialiasing fringed them in colour on the
        // plate, which is not the window's).
        Text {
            objectName: "plotPlateLabel"
            visible: root.isLabel
            renderType: Text.CurveRendering
            textFormat: Text.PlainText
            text: root.text
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.labelPointSize
            font.weight: Font.DemiBold
            color: root.plotColors.plotText
            height: root.labelHeight
            verticalAlignment: Text.AlignVCenter
            Accessible.ignored: true
        }
    }
}
