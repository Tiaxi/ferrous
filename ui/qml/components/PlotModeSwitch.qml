// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import FerrousUi 1.0
import "." as Components
import "../logic/VisualizationModes.js" as VisualizationModes

// The visualization's mode switch: two tool buttons on one plate,
// Spectrogram and Waveform, the current one checked, as a neutral plate
// (PlotToolButton's `segment`). Set `revealed` from the pane's pointer and
// `focusInside`: hidden, the buttons stay Tab stops. The buttons are 4 px
// apart with 4 px around them, so a button's focus ring, 3 px out from it,
// stays inside the plate with 1 px of the plate outside it, and 1 px clear
// of the other button, whose checked edge it never touches (2 px apart
// and in, the ring ran over the plate's edge and onto the checked one's;
// at 3 px around them it met the plate's edge).
Components.PlotPlate {
    id: root
    objectName: "visualizationModeSwitch"
    padding: 4
    contentSpacing: 4

    required property int selectedMode
    required property var setMode
    property var pointerActivity: null
    // The pane, which the buttons' tooltips keep inside.
    property Item toolTipBounds: null
    readonly property bool pointerHovered: switchHover.hovered
    // Whether keyboard focus is on either button.
    readonly property bool focusInside: {
        for (let i = 0; i < buttons.count; ++i) {
            const button = buttons.itemAt(i)
            if (button && button.activeFocus) {
                return true
            }
        }
        return false
    }

    Accessible.name: I18n.i18nc("@label", "Visualization")

    HoverHandler {
        id: switchHover
    }
    // The handler's point changes at every frame of playback, with the
    // pointer at rest (#907).
    HoverPosition {
        handler: switchHover
        onScenePositionChanged: {
            if (root.pointerActivity) {
                root.pointerActivity(scenePosition.x, scenePosition.y)
            }
        }
    }

    Repeater {
        id: buttons
        model: VisualizationModes.modes(String(Qt.resolvedUrl("../assets/")))

        delegate: Components.PlotToolButton {
            required property int index
            required property var modelData
            objectName: "visualizationModeButton" + index
            plotColors: root.plotColors
            uiPalette: root.uiPalette
            text: modelData.name
            icon.name: modelData.iconName
            icon.source: modelData.iconSource
            segment: true
            plate: root
            toolTipBounds: root.toolTipBounds
            checked: root.selectedMode === index
            Accessible.onPressAction: root.setMode(index)
            onClicked: root.setMode(index)
        }
    }
}
