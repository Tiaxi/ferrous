// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "." as Components

// A track's place among the tracks marked to play next: a bare number, in
// the accent read as text, right-aligned in the room it is given so that
// every place lines up on one axis, and a tooltip that names what it
// counts. Every list that shows the marks shows them with it, so they read
// alike. No plate or pill: a row already has its fill, and the number is
// its own mark.
Text {
    id: root

    required property var uiPalette
    // The place, from 1; 0 for a track that is not marked.
    property int place: 0
    // How many tracks are marked.
    property int count: 0
    // On a selected or a hovered row, where it steps up with the row's
    // number beside it.
    property bool selected: false
    property bool hovered: false
    // Whether the pointer is over it, which shows the tooltip. A list whose
    // row takes the hover in a pointer area over the mark says so here.
    property bool pointerOver: hover.hovered

    readonly property string toolTipText: I18n.i18nc(
        "@info:tooltip %1 is a track's place among the tracks marked to play next, %2 how many are marked",
        "Marked to play next: %1 of %2", root.place, Math.max(root.place, root.count))

    visible: root.place > 0
    horizontalAlignment: Text.AlignRight
    verticalAlignment: Text.AlignVCenter
    textFormat: Text.PlainText
    text: String(root.place)
    font.family: root.uiPalette.baseFont.family
    // The design's small text, beside the row's number at the base size:
    // at 0.85 of it, and shrunk to its lane, a 24 pt place was 71 % of the
    // number. Main's playNextDigitMetrics, which sizes the queue's lane for
    // a digit of it, has the same font.
    font.pointSize: root.uiPalette.smallPointSize
    font.weight: Font.DemiBold
    font.features: root.uiPalette.tabularFigures
    // A larger number shrinks only where the room it is given is short of
    // it, as beside the glyph of a playing row marked from place 10 on.
    fontSizeMode: Text.HorizontalFit
    minimumPointSize: root.uiPalette.basePointSize * 0.6
    color: root.uiPalette.playNextOn(root.selected, root.hovered)

    HoverHandler {
        id: hover
    }

    // Made only while the pointer is over the number: a list has a mark in
    // every row it makes, and few are hovered.
    Loader {
        anchors.fill: parent
        active: root.pointerOver && root.visible
        sourceComponent: Components.PlainToolTip {
            objectName: "playNextMarkToolTip"
            message: root.toolTipText
            delay: Kirigami.Units.toolTipDelay
            visible: true
        }
    }
}
