// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// The Visualization page's measure (PageMeasure): its rows, in its order,
// with its labels and texts, for its size before it is made.
Preferences.PageMeasure {
    id: root

    required property var spectrogramFftChoices
    property string resetZoomShortcut: ""

    // As the page's: 9 grid units, or what the widest box needs.
    readonly property real comboWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 9, comboBoxes.implicitWidth))

    Item {
        readonly property bool formRow: false

        // Every box's options in one: as wide as the widest box.
        Components.DialogComboBox {
            id: comboBoxes
            model: [
                I18n.i18nc("@item:inlistbox spectrogram view", "Downmix"),
                I18n.i18nc("@item:inlistbox spectrogram view", "Per channel"),
                I18n.i18nc("@item:inlistbox spectrogram display", "Rolling"),
                I18n.i18nc("@item:inlistbox spectrogram display", "Centered"),
                I18n.i18nc("@item:inlistbox channel buttons", "Never"),
                I18n.i18nc("@item:inlistbox channel buttons", "On hover"),
                I18n.i18nc("@item:inlistbox channel buttons", "Always")
            ].concat(root.spectrogramFftChoices.map(function(size) { return String(size) }))
        }
    }

    Components.FormGroupGap {
        uiPalette: root.uiPalette
        first: true
        heading: I18n.i18nc("@title:group visualization preferences", "Analysis")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Channels:")
        Layout.preferredWidth: root.comboWidth
        implicitHeight: comboBoxes.implicitHeight
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "FFT window:")
        Layout.preferredWidth: root.comboWidth
        implicitHeight: comboBoxes.implicitHeight
    }

    Preferences.DbRangeRow {
        Kirigami.FormData.label: I18n.i18nc("@label:slider", "Dynamic range:")
        uiPalette: root.uiPalette
        settings: root.settings
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Frequency axis:")
        text: I18n.i18nc("@option:check", "Logarithmic scale")
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Limit to 22.05 or 24 kHz")
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        checkBox: root.probes ? root.probes.checkBox : null
        trailingSpace: 0
        text: I18n.i18nc("@info", "High-resolution tracks show up to 22.05 kHz for rates of the 44.1 kHz "
            + "family and 24 kHz for others, instead of up to half their sample rate.")
    }

    Components.FormGroupGap {
        uiPalette: root.uiPalette
        heading: I18n.i18nc("@title:group visualization preferences", "Display")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Scrolling:")
        Layout.preferredWidth: root.comboWidth
        implicitHeight: comboBoxes.implicitHeight
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Show:")
        text: I18n.i18nc("@option:check", "Axis labels and time scale")
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Frequency legend in Pan and Phase")
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Frame rate")
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Crosshair on hover")
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        checkBox: root.probes ? root.probes.checkBox : null
        text: I18n.i18nc("@info", "In centered mode, a right-click seeks to the crosshair.")
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Level meter:")
        text: I18n.i18nc("@option:check after the label Level meter", "Show at the end of each lane")
    }

    Components.FormGroupGap {
        uiPalette: root.uiPalette
        heading: I18n.i18nc("@title:group visualization preferences", "Interaction")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Mute and solo buttons:")
        Layout.preferredWidth: root.comboWidth
        implicitHeight: comboBoxes.implicitHeight
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Zoom:")
        text: I18n.i18nc("@option:check", "Scroll to zoom in and out")
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        checkBox: root.probes ? root.probes.checkBox : null
        text: root.resetZoomShortcut.length > 0
            ? I18n.i18nc("@info %1 is the shortcut of View › Reset Zoom", "Drag with the middle button to move a zoomed waveform or centered spectrogram. %1 resets the zoom.", root.resetZoomShortcut)
            : I18n.i18nc("@info", "Drag with the middle button to move a zoomed waveform or centered spectrogram.")
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Default zoom:")
        text: I18n.i18nc("@option:check", "Stretch tracks shorter than the view to fill it")
    }
}
