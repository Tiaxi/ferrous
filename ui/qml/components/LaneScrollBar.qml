// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami

// The scrollbar of the library tree and the queue: it lies over the 8 px
// lane on the right that the rows' text keeps clear of, where their tints
// and rings end while it shows, so its thumb is alone there, and shows only
// while the list is longer than its view. A 4 px thumb that widens under
// the pointer.
ScrollBar {
    id: root

    required property var uiPalette
    readonly property real lane: Kirigami.Units.largeSpacing
    // Room added to the lane on its outer side, which keeps the thumb that
    // much further from it: a lane beside a pane divider keeps the resting
    // thumb 4 px off it, where 2 px read as a doubled rule.
    property real outerGap: 0
    readonly property bool engaged: root.hovered || root.pressed

    policy: ScrollBar.AsNeeded
    // AsNeeded shows it only when the content is larger than the view; it
    // stays shown rather than fading out, so the lane is never a surprise.
    visible: root.size < 1.0 && root.policy !== ScrollBar.AlwaysOff
    interactive: true
    implicitWidth: root.lane + root.outerGap
    padding: 0
    minimumSize: Math.min(1, Kirigami.Units.gridUnit * 2 / Math.max(1, root.height))

    background: Item {}

    contentItem: Item {
        implicitWidth: root.lane + root.outerGap

        Rectangle {
            objectName: "laneScrollBarThumb"
            anchors.right: parent.right
            anchors.rightMargin: (root.engaged ? 1 : 2) + root.outerGap
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: root.engaged ? root.lane - 2 : root.lane / 2
            radius: width / 2
            // Opaque, on the view the lane always shows: at rest 3:1 and
            // more, stepping up under the pointer and when held.
            color: root.pressed ? root.uiPalette.scrollThumbPressed
                : (root.engaged ? root.uiPalette.scrollThumbHovered : root.uiPalette.scrollThumb)
        }
    }
}
