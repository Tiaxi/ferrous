// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls
import FerrousUi 1.0
import "../logic/ChannelLabels.js" as ChannelLabels

Item {
    id: root
    required property var controller
    required property var colors
    required property real topInset
    required property var plot
    required property size corner
    // Only the label follows the fade. Keep the selectors in place while
    // the pointer approaches them or a channel popup stays open.
    required property bool cornerShown
    required property real readoutY
    readonly property bool channelHovered: pair.visible && (first.hovered || second.hovered)
    readonly property rect legendBounds: legend.visible
        ? Qt.rect(legend.x, legend.y, legend.width, legend.height) : Qt.rect(0, 0, 0, 0)
    required property real controlsLevel
    readonly property bool phase: controller.shownMode === 3
    readonly property var labels: {
        const list = []
        const positions = controller.channelLayout.labels
        for (let i = 0; i < controller.channelCount; ++i)
            list.push(ChannelLabels.label(controller.channelCount, i, positions))
        return list
    }

    Row {
        id: pair
        spacing: 4
        x: 6
        y: Math.max(root.topInset, root.width < width + root.corner.width + 12 ? root.corner.height : 0) + 6
        visible: root.controller.channelCount > 2
        opacity: first.activeFocus || second.activeFocus || first.popup.visible || second.popup.visible ? 1 : root.controlsLevel
        enabled: opacity > 0

        component Channel: ComboBox {
            required property int side
            objectName: "spectralChannel" + side
            model: root.labels
            // Reapply the selection when a new set of speaker labels
            // replaces the model, even if the pair itself hasn't changed.
            currentIndex: root.controller.channels[side] < model.length ? root.controller.channels[side] : -1
            width: Math.max(64, Math.ceil(font.pixelSize * 5.2))
            palette.button: root.colors.plotPlate
            palette.buttonText: root.colors.plotText
            palette.text: root.colors.plotText
            palette.base: root.colors.plotStrip
            palette.window: root.colors.plotStrip
            palette.windowText: root.colors.plotText
            Accessible.name: side === 0 ? I18n.i18nc("@label:listbox", "First channel")
                                        : I18n.i18nc("@label:listbox", "Second channel")
            Accessible.description: ChannelLabels.name(currentText)
            onActivated: index => root.controller.chooseChannel(side, index)
        }
        Channel { id: first; side: 0 }
        Channel { id: second; side: 1 }
    }

    component Caption: Text {
        textFormat: Text.PlainText
        color: root.colors.plotText
        style: Text.Outline
        styleColor: root.colors.plotOutline
        font.pixelSize: Math.max(11, Math.round(Qt.application.font.pixelSize * 0.9))
    }

    Repeater {
        model: root.phase ? ["−180°", "−90°", "0°", "+90°", "+180°"]
            : [I18n.i18nc("@label pan position", "Left"), "",
               I18n.i18nc("@label pan position", "Center"), "",
               I18n.i18nc("@label pan position", "Right")]
        delegate: Item {
            required property int index
            required property string modelData
            width: root.width
            y: Math.round(index * (root.height - 1) / 4)
            visible: root.controller.uiBridge.showSpectrogramScale && modelData.length > 0
            Rectangle {
                visible: parent.index > 0 && parent.index < 4
                width: parent.width
                height: 1
                color: root.colors.plotGuide
                opacity: 0.6
            }
            Caption {
                objectName: "spectralAxisLabel" + parent.index
                anchors.right: parent.right
                anchors.rightMargin: 8 + (parent.index === 0 && root.cornerShown ? root.corner.width : 0)
                y: parent.index === 0 ? (root.cornerShown ? root.topInset : 0) + 4
                    : parent.index === 4 ? -height - 4 : -height / 2
                visible: Math.abs(root.readoutY - (parent.y + y + height / 2)) > height + 6
                    && (parent.index === 2 || root.height / 4 > height + 4)
                    && (parent.index !== 0 || !pair.visible || pair.opacity === 0 || x > pair.x + pair.width + 4)
                text: parent.modelData
            }
        }
    }

    Rectangle {
        id: legend
        objectName: "spectralFrequencyLegend"
        visible: root.controller.uiBridge.showFrequencyLegend
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 6
        color: root.colors.plotPlate
        border.color: root.colors.plotPlateEdge
        radius: 5
        width: Math.min(root.width - 70, Math.max(236, captions.implicitWidth + 16))
        height: captions.height + 19
        function tint(hz) {
            return root.plot ? root.plot.prismColor(hz, root.controller.uiBridge.dbRange) : "black"
        }
        Accessible.role: Accessible.Graphic
        Accessible.name: I18n.i18nc("@info", "Frequency increases from blue through green to red.")
        Rectangle {
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 7 }
            height: 6
            radius: 2
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: legend.tint(100) }
                GradientStop { position: 0.06; color: legend.tint(150) }
                GradientStop { position: 0.17; color: legend.tint(332) }
                GradientStop { position: 0.28; color: legend.tint(760) }
                GradientStop { position: 1/3; color: legend.tint(1100) }
                GradientStop { position: 0.39; color: legend.tint(1320) }
                GradientStop { position: 0.5; color: legend.tint(1876) }
                GradientStop { position: 0.61; color: legend.tint(2680) }
                GradientStop { position: 2/3; color: legend.tint(3200) }
                GradientStop { position: 0.75; color: legend.tint(5050) }
                GradientStop { position: 1; color: legend.tint(20000) }
            }
        }
        Item {
            id: captions
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 6 }
            implicitWidth: 4 * Math.max(bass.implicitWidth, mid.implicitWidth, treble.implicitWidth, high.implicitWidth) + 18
            implicitHeight: bass.implicitHeight
            Caption { id: bass; text: I18n.i18nc("@label frequency", "%1 Hz", 100) }
            Caption { id: mid; x: parent.width / 3 - width / 2; text: I18n.i18nc("@label frequency", "%1 kHz", 1.1) }
            Caption { id: treble; x: 2 * parent.width / 3 - width / 2; text: I18n.i18nc("@label frequency", "%1 kHz", 3.2) }
            Caption { id: high; anchors.right: parent.right; text: I18n.i18nc("@label frequency", "%1 kHz", 20) }
        }
    }
}
