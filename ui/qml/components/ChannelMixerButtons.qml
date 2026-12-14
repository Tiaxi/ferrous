// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import FerrousUi 1.0
import "." as Components

// Shared by the plot's corner and both forms of the viewer's toolbar.
Row {
    id: root
    required property Item mixer
    required property var plotColors
    required property var uiPalette
    property Item plate: null
    readonly property bool focusInside: toggle.activeFocus || reset.activeFocus
    visible: !!mixer && mixer.levelsAvailable
    spacing: 4

    Components.PlotToolButton {
        id: reset
        objectName: "resetAllChannelLevels"
        visible: root.visible && root.mixer.mixerRequested
        enabled: visible && root.mixer.levels.length > 0
        opacity: enabled ? 1 : 0.45
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        plate: root.plate
        toolTipBounds: root.mixer
        text: I18n.i18nc("@action:button", "Reset All Channel Levels")
        icon.name: "edit-reset"
        onClicked: root.mixer.uiBridge.resetChannelLevels()
    }

    Components.PlotToolButton {
        id: toggle
        objectName: "channelMixerButton"
        plotColors: root.plotColors
        uiPalette: root.uiPalette
        plate: root.plate
        toolTipBounds: root.mixer
        text: I18n.i18nc("@action:button", "Channel Mixer")
        toolTipText: !root.mixer || root.mixer.mixerFits ? text
            : root.mixer.controlsInViewer
                ? I18n.i18nc("@info:tooltip", "Enlarge the view to show all channel levels")
                : I18n.i18nc("@info:tooltip", "Open Channel Mixer in Viewer")
        icon.name: "view-media-equalizer"
        checkable: true
        checked: !!root.mixer && root.mixer.mixerActive
        onToggled: checked = Qt.binding(() => !!root.mixer && root.mixer.mixerActive)
        onClicked: root.mixer.toggleMixer()
    }
}
