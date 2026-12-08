// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import org.kde.kirigami 2.20 as Kirigami
import "../logic/ColorUtils.js" as ColorUtils

// The background of a list row, shared by the library tree and the queue.
// Put it first in a row delegate, which it fills to the list's right edge.
// While a scrollbar shows, a list sets scrollbarLane to its lane, also
// one that lies over the rows' right end: every state's rectangle, the
// hover, the tint and the ring, ends at the lane, and the thumb is alone
// in it. Without one, they all end where the pane does.
//
// - hovered: the hover tint, which fades in and out: the main window's
//   library and queue set the stronger rowHover;
// - selected: the selection tint, or the inactive one while the list has
//   no keyboard focus;
// - focused (the current row of a list with keyboard focus, while the
//   keyboard is in use): a ring, 1 px, and 2 px from a 15 pt font up, so
//   it keeps its weight beside the text (at 24 pt a 1 px ring was a
//   hairline), 1 px in from the row's left side and, with no scrollbar's
//   lane, its right one, where a pane's divider or the window's edge meets
//   it (on the row's edge it ran into the divider as one thick rule);
//   on a selected row, the tint stays flush with the row's sides, as on
//   the selected rows beside it, and the ring alone is inset over it (inset
//   with the ring, the current row of a run of selected rows stepped its
//   tint 1 px in); on an unselected row, the ring alone, as in Breeze. Both
//   end at the lane: the thumb over the ring broke its end, and the tint
//   going on alone under the lane was a tab on it.
// Selection and focus change at once.
//
// - selectedHover (the queue's): a selected row under the pointer steps
//   its selection tint toward the text colour, with the hover tint's own
//   fade, so it answers the pointer as the other rows do.
//
// - pressed (the queue's): a selected row held down by the pointer takes
//   the more intense selectionPressed at once, and gives it up at once, so a
//   press reads apart from a hover.
//
// - opaque: the row also paints the view colour under its tints and in
//   the lane, so a row that slides over another while its list moves rows
//   hides it.
//
// - topRule (the library's, on a library folder's row after the first): a
//   1 px rule in the hairline colour across the row's top, inside the row
//   and as wide as its states, under them: the hover tints it, the
//   selection covers it and the ring runs over it.
//
// - selectionRule (Edit Tags', on a selected row under another): a 1 px
//   line across the row's top, inset selectionRuleInset at each end, in
//   the tint mixed halfway toward the view, over the tint, so that two
//   selected rows read as two where a wrapped title leaves no gap of text
//   between them (a run of selected rows was one slab). The current row's
//   ring is its boundary instead.
Item {
    id: root

    required property var uiPalette
    property bool hovered: false
    // The hover tint: the window's, or a list's own.
    property color hoverColor: root.uiPalette.hover
    property bool selected: false
    // Whether the list has keyboard focus: its selection is the inactive
    // tint otherwise.
    property bool active: true
    property bool focused: false
    property bool opaque: false
    // The room on the right the row's states leave free, for a scrollbar's
    // lane while it shows.
    property real scrollbarLane: 0
    property bool selectedHover: false
    property bool pressed: false
    property bool topRule: false
    // The top rule's colour: a header row's hairline, or a list's own.
    property color topRuleColor: root.uiPalette.hairline
    property bool selectionRule: false
    property real selectionRuleInset: Kirigami.Units.largeSpacing
    // Whether the hover tint shows, while it fades out too: what the row's
    // text stands on, which a mark readable only off the hover would fall
    // short on until the fade ends.
    readonly property bool hoverShown: hoverTint.visible
    // The focus ring's stroke, and how far in from the row's sides it is
    // (on the right, only where no scrollbar's lane keeps it clear).
    readonly property int ringWidth: Math.max(1, Math.round(root.uiPalette.fontScale))
    readonly property int ringInset: 1

    readonly property color selectionColor: root.active ? root.uiPalette.selection : root.uiPalette.selectionInactive
    // How far the selection has stepped toward its hovered colour: the
    // hover tint's opacity, which fades in and out.
    readonly property real selectionHoverLevel: root.selectedHover ? hoverTint.opacity : 0
    readonly property color tintColor: !root.selected
        ? "transparent"
        : root.pressed ? root.uiPalette.selectionPressed
        : (root.selectionHoverLevel > 0
            ? ColorUtils.mixColor(root.selectionColor,
                                  root.active ? root.uiPalette.selectionHovered
                                              : root.uiPalette.selectionInactiveHovered,
                                  root.selectionHoverLevel)
            : root.selectionColor)

    anchors.fill: parent
    anchors.rightMargin: root.scrollbarLane

    Rectangle {
        objectName: "rowBackgroundBase"
        anchors.fill: parent
        anchors.rightMargin: -root.scrollbarLane
        color: root.uiPalette.view
        visible: root.opaque
    }

    Rectangle {
        objectName: "rowBackgroundRule"
        width: parent.width
        height: 1
        color: root.topRuleColor
        visible: root.topRule
    }

    Rectangle {
        id: hoverTint
        objectName: "rowBackgroundHover"
        anchors.fill: parent
        color: root.hoverColor
        opacity: root.hovered ? 1 : 0
        visible: opacity > 0

        Behavior on opacity {
            enabled: Kirigami.Units.shortDuration > 0
            NumberAnimation {
                duration: Kirigami.Units.shortDuration
                easing.type: Easing.OutCubic
            }
        }
    }

    // The selected, focused row's tint where the ring's inset leaves the
    // row's sides.
    Rectangle {
        objectName: "rowBackgroundFocusedFill"
        anchors.fill: parent
        color: root.tintColor
        visible: root.selected && root.focused
    }

    Rectangle {
        id: tint
        objectName: "rowBackgroundTint"
        anchors.fill: parent
        anchors.leftMargin: root.focused ? root.ringInset : 0
        anchors.rightMargin: root.focused && root.scrollbarLane <= 0 ? root.ringInset : 0
        color: root.tintColor
        border.width: root.focused ? root.ringWidth : 0
        border.color: root.uiPalette.focusRing
        visible: root.selected || root.focused
    }

    Rectangle {
        objectName: "rowBackgroundSelectionRule"
        x: root.selectionRuleInset
        width: parent.width - 2 * root.selectionRuleInset
        height: 1
        color: ColorUtils.mixColor(root.tintColor, root.uiPalette.view, 0.5)
        visible: root.selectionRule && root.selected && !root.focused
    }
}
