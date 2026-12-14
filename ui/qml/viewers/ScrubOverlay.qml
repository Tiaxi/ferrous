// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Shapes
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
    property real origin: -1
    property int percent: 0
    property bool engaged: false
    property bool armed: false
    property real pressedPlay: 0
    readonly property string track: bridge.currentTrackPath
    onTrackChanged: finish()
    // Stop, a transport command, an output change or a failed decoder
    // can end the gesture before the button comes up.
    readonly property bool outputActive: bridge.scrubbing
    onOutputActiveChanged: if (!outputActive) finish()
    onPlotChanged: finish()
    onVisibleChanged: if (!visible) finish()
    onEnabledChanged: if (!enabled) finish()
    Component.onDestruction: finish()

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
            if (root.plot && root.track.length > 0) {
                root.pressedPlay = root.bridge.currentPlaySerial
                root.origin = root.plot.scrubTimeAt(eventPoint.position.x)
                root.armed = root.origin >= 0
                    && (root.cutSeconds < 0 || root.origin < root.cutSeconds)
            }
        }
        onActiveChanged: if (!active) root.finish()
        onPointChanged: {
            if (active && (point.pressedButtons & Qt.LeftButton))
                root.move(point.scenePosition.x - point.scenePressPosition.x)
        }
    }

    Shape {
        id: line
        objectName: "scrubOrigin"
        readonly property real start: root.engaged && root.plot ? root.plot.visibleStartSeconds : NaN
        readonly property real end: root.engaged && root.plot ? root.plot.visibleEndSeconds : NaN
        visible: root.engaged && end > start && root.origin >= start && root.origin < end
        x: visible ? Math.floor((root.origin - start) * root.width / (end - start)) + 0.5 : 0
        height: root.height
        width: 1
        ShapePath {
            strokeColor: root.dark ? "#ffdf42" : "#795000"
            strokeWidth: 1
            strokeStyle: ShapePath.DashLine
            dashPattern: [1, 3]
            capStyle: ShapePath.RoundCap
            fillColor: "transparent"
            startX: 0
            startY: 0
            PathLine { x: 0; y: line.height }
        }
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
