// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T
import FerrousUi 1.0
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/KeyUtils.js" as KeyUtils

// Keep the readout in a fixed cell so the handle stays under the pointer.
Item {
    id: root
    required property var plotColors
    required property var uiPalette
    required property string channelName
    required property real pointSize
    required property int setting
    property bool panning: false
    required property string levelSource
    signal adjusted(int setting)
    signal dismissed()
    readonly property bool focusInside: slider.activeFocus
    // A mouse click can leave focus here long after the pointer has left.
    readonly property bool adjusting: slider.pressed || slider.visualFocus
    readonly property int minimumWidth: readout.width + uiPalette.scaledSize(64)
    // The bridge uses half-dB attenuation steps, with 121 for silence.
    // Expose the dB values themselves to assistive technology.
    function panText(value) {
        if (value === 0) return I18n.i18nc("@label stereo pan centered", "C")
        return value < 0 ? I18n.i18nc("@label stereo pan left", "L %1", -value)
                         : I18n.i18nc("@label stereo pan right", "R %1", value)
    }
    readonly property string levelText: panning ? panText(slider.value) : slider.value <= slider.from
        ? I18n.i18nc("@label channel volume in decibels", "−∞ dB")
        : I18n.i18nc("@label channel volume in decibels", "%1 dB",
            slider.value.toLocaleString(Qt.locale(), "f", slider.value % 1 ? 1 : 0))

    T.Slider {
        id: slider
        objectName: root.panning ? "channelPanSlider" : "channelLevelSlider"
        anchors.left: parent.left
        anchors.right: readout.left
        anchors.rightMargin: 6
        height: parent.height
        from: root.panning ? -100 : -60.5
        to: root.panning ? 100 : 0
        stepSize: root.panning ? 1 : 0.5
        snapMode: T.Slider.SnapAlways
        focusPolicy: Qt.StrongFocus
        // A hidden slider can still own the window's focus and take keys.
        onVisibleChanged: if (!visible) focus = false
        hoverEnabled: true
        padding: 3
        Accessible.name: root.panning ? I18n.i18nc("@label:slider %1 is a channel", "Pan of %1", root.channelName)
            : I18n.i18nc("@label:slider %1 is a channel", "Volume of %1", root.channelName)
        Accessible.description: root.levelText
        property string pressedSource: ""
        onPressedChanged: if (pressed) pressedSource = root.levelSource
        onMoved: {
            if (!pressed || pressedSource === root.levelSource)
                root.adjusted(root.panning ? Math.round(value) : -Math.round(value * 2))
        }
        Binding on value {
            when: !slider.pressed
            value: root.panning ? root.setting : -root.setting / 2
            restoreMode: Binding.RestoreNone
        }
        Keys.onShortcutOverride: function(event) {
            event.accepted = KeyUtils.isUnmodified(event) && ((root.panning && event.key === Qt.Key_0) || [Qt.Key_Left, Qt.Key_Right,
                Qt.Key_Up, Qt.Key_Down, Qt.Key_Home, Qt.Key_End, Qt.Key_Escape].includes(event.key))
        }
        Keys.onEscapePressed: root.dismissed()
        Keys.onPressed: function(event) {
            if (!KeyUtils.isUnmodified(event)) return
            if (root.panning && event.key === Qt.Key_0) {
                root.adjusted(0)
                event.accepted = true
            } else if (event.key === Qt.Key_End || event.key === Qt.Key_Home) {
                root.adjusted(root.panning ? (event.key === Qt.Key_End ? 100 : -100)
                    : event.key === Qt.Key_End ? 0 : 121)
                event.accepted = true
            } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                // A horizontal Slider handles only Left and Right.
                const step = event.key === Qt.Key_Up ? -1 : 1
                root.adjusted(root.panning ? Math.max(-100, Math.min(100, root.setting - step))
                    : Math.max(0, Math.min(121, root.setting + step)))
                event.accepted = true
            }
        }
        TapHandler {
            onDoubleTapped: root.adjusted(0)
        }

        background: Rectangle {
            anchors.centerIn: parent
            width: slider.availableWidth
            height: 4
            radius: 2
            color: ColorUtils.withAlpha(root.plotColors.plotText, 0.25)
            Rectangle {
                visible: root.panning
                anchors.centerIn: parent
                width: 2
                height: 10
                color: root.plotColors.plotText
            }
            Rectangle {
                height: parent.height
                x: root.panning ? Math.min(0.5, slider.visualPosition) * parent.width : 0
                width: parent.width * Math.abs(slider.visualPosition - (root.panning ? 0.5 : 0))
                radius: parent.radius
                color: root.plotColors.plotText
            }
        }
        handle: Rectangle {
            width: Math.round(slider.height * 0.52)
            height: width
            radius: width / 2
            x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
            y: Math.round((slider.height - height) / 2)
            color: root.plotColors.plotText
            border.width: 1
            border.color: root.plotColors.plotBg
            scale: slider.hovered || slider.pressed ? 1.15 : 1
        }
        Rectangle {
            anchors.fill: parent
            visible: slider.visualFocus
            color: "transparent"
            radius: 4
            border.width: 2
            border.color: root.plotColors.plotFocusRing
        }
    }

    FontMetrics { id: metrics; font: readout.font }
    Text {
        id: readout
        objectName: root.panning ? "channelPanReadout" : "channelLevelReadout"
        anchors.right: parent.right
        height: parent.height
        width: root.panning ? Math.ceil(Math.max(...[-100, 0, 100].map(value =>
            metrics.advanceWidth(root.panText(value))))) + 4
            : Math.ceil(metrics.advanceWidth(I18n.i18nc("@label channel volume in decibels", "%1 dB",
            (-88.8).toLocaleString(Qt.locale(), "f", 1)))) + 4
        text: root.levelText
        textFormat: Text.PlainText
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.pointSize
        color: root.plotColors.plotText
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: Text.AlignRight
        Accessible.ignored: true
    }
}
