// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import "../components" as Components
import FerrousUi
import org.kde.kirigami as Kirigami

Item {
    id: root
    required property var plot
    required property var bridge
    required property var colors
    required property bool dark
    required property real topInset
    required property real cutSeconds
    required property point hoverPosition
    required property bool hoverOnPlot
    readonly property real markerMargin: 4
    readonly property bool markerHovered: enabled && !engaged && hoverOnPlot
        && markerAt(hoverPosition.x)

    function markerAt(x) {
        return line.visible && x >= 0 && x < width && Math.abs(line.x - x) <= markerMargin
    }

    property real origin: -1
    property int percent: 0
    property bool engaged: false
    property bool armed: false
    property bool clickable: false
    property real pressedPlay: 0
    readonly property string track: bridge.currentTrackPath
    onTrackChanged: resetGesture()
    // Stop, a transport command, an output change or a failed decoder
    // can end the gesture before the button comes up.
    readonly property bool outputActive: bridge.scrubbing
    onOutputActiveChanged: if (!outputActive) finish()
    onPlotChanged: resetGesture()
    onVisibleChanged: if (!visible) resetGesture()
    onEnabledChanged: if (!enabled) resetGesture()
    Component.onDestruction: finish()

    function resetGesture() {
        clickable = false
        clickedPlay = -1
        finish()
    }

    function finish() {
        armed = false
        if (engaged) {
            engaged = false
            bridge.endScrub()
        }
    }

    // The press location in the window stays fixed even as the yellow
    // line, anchored to the audio, scrolls out of view.
    function move(distance) {
        if (!armed || (!engaged && Math.abs(distance) < Qt.styleHints.startDragDistance))
            return
        const magnitude = Math.min(1, Math.max(0, Math.abs(distance) - 3) / 147)
        const speed = Math.sign(distance) * Math.round(100 * Math.pow(magnitude, 1.35))
        if (!engaged) {
            // The same file can have started another play since the press.
            if (bridge.currentPlaySerial !== pressedPlay) {
                finish()
                return
            }
            clickable = false
            clickedPlay = -1
            percent = speed
            engaged = bridge.beginScrub(origin, speed / 100)
            armed = engaged
        } else if (speed !== percent) {
            percent = speed
            bridge.setScrubRate(speed / 100)
        }
    }

    // A passive grab leaves both clicks of the viewer's double-click
    // alone. The layer above this one gets first refusal for its buttons.
    PointHandler {
        id: pointer
        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        // Opening fullscreen on a double-click can move the handler to
        // another window while it is still active. Each new press gets
        // its own passive grab even when active never changed.
        onGrabChanged: (transition, eventPoint) => {
            if (transition !== PointerDevice.GrabPassive)
                return
            root.finish()
            root.clickable = false
            if (root.plot && root.track.length > 0) {
                root.pressedPlay = root.bridge.currentPlaySerial
                root.origin = root.plot.scrubTimeAt(eventPoint.position.x)
                root.armed = root.origin >= 0
                    && (root.cutSeconds < 0 || root.origin < root.cutSeconds)
                root.hitMarker = root.markerAt(eventPoint.position.x)
                root.clickable = root.armed || root.hitMarker
            }
        }
        onActiveChanged: if (!active) root.finish()
        onPointChanged: {
            if (active && (point.pressedButtons & Qt.LeftButton))
                root.move(point.scenePosition.x - point.scenePressPosition.x)
        }
    }

    // A click is effective on release, even if Space follows immediately.
    // The viewer recognizes a double-click on the second press, before
    // reparenting the plot. Restore what the first click replaced.
    property real previousMarker: -1
    property real clickedPlay: -1
    property bool hitMarker: false
    function cancelClick() {
        // The viewer also accepts double-clicks outside the plot (meter).
        if (pointer.active && clickedPlay === bridge.currentPlaySerial)
            bridge.setPlaybackMarker(previousMarker)
        resetGesture()
    }

    TapHandler {
        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onTapped: {
            root.clickedPlay = -1
            if (!root.clickable || root.pressedPlay !== root.bridge.currentPlaySerial)
                return
            root.previousMarker = root.bridge.playbackMarkerSeconds
            root.clickedPlay = root.pressedPlay
            root.bridge.setPlaybackMarker(root.hitMarker ? -1 : root.origin)
        }
    }

    // Show the whole click target without taking hover from the plot.
    Rectangle {
        visible: root.markerHovered
        x: Math.max(0, line.x - root.markerMargin)
        width: Math.min(root.width, line.x + root.markerMargin) - x
        height: root.height
        color: line.ink
        opacity: 0.22
    }

    Components.PlainToolTip {
        objectName: "playbackMarkerToolTip"
        message: I18n.i18nc("@info:tooltip", "Click to clear playback marker")
        visible: root.markerHovered && !pointer.active
        delay: Kirigami.Units.toolTipDelay
        readonly property real gap: root.markerMargin + Kirigami.Units.largeSpacing
        x: !root.markerHovered ? 0 : line.x + gap + implicitWidth <= root.width
            ? line.x + gap : line.x - gap - implicitWidth
        y: !root.markerHovered ? 0
            : Math.max(0, Math.min(root.height - implicitHeight, root.hoverPosition.y - implicitHeight / 2))
    }

    Components.PlaybackMarker {
        id: line
        objectName: "scrubOrigin"
        dark: root.dark
        readonly property real seconds: root.engaged ? root.origin : root.bridge.playbackMarkerSeconds
        readonly property real start: seconds >= 0 && root.plot ? root.plot.visibleStartSeconds : NaN
        readonly property real end: seconds >= 0 && root.plot ? root.plot.visibleEndSeconds : NaN
        visible: end > start && seconds >= start && seconds < end
        x: visible ? Math.floor((seconds - start) * root.width / (end - start)) + 0.5 : 0
        height: root.height
    }

    Rectangle {
        visible: root.engaged
        anchors.horizontalCenter: parent.horizontalCenter
        y: root.topInset + Kirigami.Units.smallSpacing
        width: speedLabel.implicitWidth + 4 * Kirigami.Units.smallSpacing
        height: speedLabel.implicitHeight + 2 * Kirigami.Units.smallSpacing
        radius: Kirigami.Units.smallSpacing
        color: root.colors.plotPlate
        border.color: root.colors.plotPlateEdge
        Text {
            id: speedLabel
            textFormat: Text.PlainText
            anchors.centerIn: parent
            color: root.colors.plotText
            text: I18n.i18nc("@info signed audio scrub speed in percent", "%1%",
                (root.percent > 0 ? "+" : "") + root.percent)
        }
    }
}
