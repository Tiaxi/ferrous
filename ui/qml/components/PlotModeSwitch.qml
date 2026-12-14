// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import FerrousUi 1.0
import "." as Components
import "../logic/KeyUtils.js" as KeyUtils
import "../logic/VisualizationModes.js" as VisualizationModes

// The visualization's mode switch: four tool buttons on one plate,
// Spectrogram, Waveform, Spectral Pan and Spectral Phase, the current one checked, as a neutral plate
// (PlotToolButton's `segment`). Set `revealed` from the pane's pointer and
// `focusInside`: hidden, the switch stays a Tab stop. It is one stop, as a
// group of radio buttons is: Tab reaches the chosen mode's button, and Left
// and Right choose the mode before or after it, the focus going with them
// (each button was a stop of its own). The buttons are 4 px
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

    property Item mixer: null
    property bool pairAvailable: false
    required property int selectedMode
    required property var setMode
    property var pointerActivity: null
    // The pane, which the buttons' tooltips keep inside.
    property Item toolTipBounds: null
    readonly property bool pointerHovered: switchHover.hovered
    // Whether keyboard focus is on either button.
    readonly property bool focusInside: {
        if (mixerButtons.focusInside) return true
        for (let i = 0; i < buttons.count; ++i) {
            const button = buttons.itemAt(i)
            if (button && button.activeFocus) {
                return true
            }
        }
        return false
    }

    Accessible.name: I18n.i18nc("@label", "Visualization")

    // The button with the keyboard's focus, or -1.
    function focusedIndex() {
        for (let i = 0; i < buttons.count; ++i) {
            const button = buttons.itemAt(i)
            if (button && button.activeFocus) {
                return i
            }
        }
        return -1
    }
    function isStepKey(event) {
        return KeyUtils.isUnmodified(event) && (event.key === Qt.Key_Left || event.key === Qt.Key_Right)
    }
    // From the focused button, as the chosen mode follows the backend.
    function stepMode(step) {
        const from = root.focusedIndex()
        if (from < 0 || buttons.count < 2) {
            return
        }
        const count = root.pairAvailable ? buttons.count : 2
        const next = (from + step + count) % count
        // The focus first, so the button it leaves is no longer focused
        // when it stops being a Tab stop.
        buttons.itemAt(next).forceActiveFocus(Qt.TabFocusReason)
        root.setMode(next)
    }
    // A mode chosen elsewhere (the menu, its shortcut) takes the focus to
    // its button, so the switch stays one Tab stop.
    onSelectedModeChanged: {
        const chosen = buttons.itemAt(root.selectedMode)
        if (chosen && !chosen.activeFocus && root.focusedIndex() >= 0) {
            chosen.forceActiveFocus(Qt.TabFocusReason)
        }
    }
    // Left and Right move between the modes rather than go to a shortcut.
    Keys.onShortcutOverride: function(event) {
        event.accepted = root.focusedIndex() >= 0 && root.isStepKey(event)
    }
    Keys.onPressed: function(event) {
        if (root.focusedIndex() >= 0 && root.isStepKey(event)) {
            root.stepMode(event.key === Qt.Key_Left ? -1 : 1)
            event.accepted = true
        }
    }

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

    Components.ChannelMixerButtons {
        id: mixerButtons
        mixer: root.mixer
        plate: root
        plotColors: root.plotColors
        uiPalette: root.uiPalette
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
            enabled: index < 2 || root.pairAvailable
            opacity: enabled ? 1 : 0.4
            checked: root.selectedMode === index
            // Only the chosen mode's button is a Tab stop. One with the
            // focus stays one until the focus has gone to the chosen one
            // (Qt warns when the focused item stops taking Tab).
            focusPolicy: checked || activeFocus ? Qt.TabFocus : Qt.NoFocus
            Accessible.onPressAction: root.setMode(index)
            onClicked: root.setMode(index)
        }
    }
}
