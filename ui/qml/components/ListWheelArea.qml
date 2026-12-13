// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import "../logic/WheelUtils.js" as WheelUtils

// The library, queue and search results scroll the same distance even
// though their rows have different padding.
MouseArea {
    id: root
    required property ListView view
    required property real pixelsPerNotch

    parent: view
    anchors.fill: parent
    acceptedButtons: Qt.NoButton
    enabled: view.interactive

    // Keep the part of a fine wheel step a pixel-aligned view rounded away.
    property real remainder: 0

    onWheel: function(wheel) {
        // Qt Wayland can label every pointer on the seat as a touchpad.
        // Finger scrolling has phases. A mouse wheel has none, and its
        // angle includes Plasma's speed factor even when it also sends pixels.
        const list = root.view
        let delta = wheel.pixelDelta.y
        if (wheel.phase === Qt.NoScrollPhase && wheel.angleDelta.y !== 0) {
            const distance = WheelUtils.verticalNotches(wheel, root.pixelsPerNotch) * root.pixelsPerNotch
            // Like a Qt scrollbar, never skip a page at high wheel speeds.
            delta = Math.max(-list.height, Math.min(list.height, distance))
        }
        if (delta === 0) {
            wheel.accepted = false
            return
        }

        wheel.accepted = true
        const first = list.originY - list.topMargin
        const last = list.originY + list.contentHeight + list.bottomMargin - list.height
        const target = Math.max(first, Math.min(last, list.contentY + root.remainder - delta))
        list.contentY = target
        root.remainder = target - list.contentY
    }
}
