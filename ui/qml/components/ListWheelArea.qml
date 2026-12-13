// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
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
    enabled: view.interactive && !view.ScrollBar.vertical.pressed

    function bounded(y) {
        const first = view.originY - view.topMargin
        const last = view.originY + view.contentHeight + view.bottomMargin - view.height
        return Math.max(first, Math.min(last, y))
    }

    // Keep the part of a fine wheel step a pixel-aligned view rounded away.
    property real remainder: 0
    property real lastY: 0
    function applyPosition(y) {
        const next = root.bounded(y)
        view.contentY = next
        root.lastY = view.contentY
        root.remainder = next - root.lastY
    }

    // Animate only wheel input. A scroll by another means, such as a
    // keyboard command or a reveal, owns the view from that point on.
    property real frameY: 0
    onFrameYChanged: {
        if (view.contentY !== root.lastY) {
            motion.stop()
            return
        }
        root.applyPosition(root.frameY)
    }
    NumberAnimation {
        id: motion
        target: root
        property: "frameY"
        duration: Kirigami.Units.shortDuration
        easing.type: Easing.OutQuad
        onDurationChanged: if (running && duration === 0) complete()
    }
    onEnabledChanged: if (!enabled) motion.stop()
    onVisibleChanged: if (!visible) motion.stop()
    Connections {
        target: root.view
        function onMovementStarted() { motion.stop() }
        function onCurrentIndexChanged() { motion.stop() }
        function onCountChanged() { motion.stop() }
        function onHeightChanged() { motion.stop() }
    }

    onWheel: function(wheel) {
        // Qt Wayland can label every pointer on the seat as a touchpad.
        // Finger scrolling has phases. A mouse wheel has none, and its
        // angle includes Plasma's speed factor even when it also sends pixels.
        const list = root.view
        const tick = wheel.phase === Qt.NoScrollPhase && wheel.angleDelta.y !== 0
        let delta = wheel.pixelDelta.y
        if (tick) {
            const distance = WheelUtils.verticalNotches(wheel, root.pixelsPerNotch) * root.pixelsPerNotch
            // Like a Qt scrollbar, never skip a page at high wheel speeds.
            delta = Math.max(-list.height, Math.min(list.height, distance))
        }
        if (delta === 0) {
            if (wheel.phase === Qt.ScrollBegin) motion.stop()
            wheel.accepted = false
            return
        }

        // Extend the destination on successive ticks. A reversal or a
        // touchpad gesture starts where the list is on screen instead.
        wheel.accepted = true
        let start = list.contentY
        if (tick && start === root.lastY) {
            if (!motion.running) start += root.remainder
            else if ((motion.to - motion.from) * delta < 0) start = motion.to
        }
        motion.stop()
        const target = root.bounded(start - delta)
        if (!tick || motion.duration === 0 || target === list.contentY) {
            root.applyPosition(target)
            return
        }
        root.lastY = list.contentY
        motion.from = list.contentY
        motion.to = target
        motion.start()
    }
}
