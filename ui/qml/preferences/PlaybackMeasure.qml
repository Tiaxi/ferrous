// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// The Playback page's measure (PageMeasure): its rows, in its order, with
// its labels and texts, for its size before it is made.
Preferences.PageMeasure {
    id: root

    // As the page's.
    readonly property real comboWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 11,
        modeComboBox.implicitWidth, showComboBox.implicitWidth))

    Item {
        readonly property bool formRow: false

        Components.DialogComboBox {
            id: modeComboBox
            model: [
                I18n.i18nc("@item:inlistbox ReplayGain mode", "Off"),
                I18n.i18nc("@item:inlistbox ReplayGain mode", "Track gain"),
                I18n.i18nc("@item:inlistbox ReplayGain mode", "Album gain"),
                I18n.i18nc("@item:inlistbox ReplayGain mode", "Auto")
            ]
        }

        Components.DialogComboBox {
            id: showComboBox
            model: [
                I18n.i18nc("@item:inlistbox where the applied ReplayGain shows", "In the status bar"),
                I18n.i18nc("@item:inlistbox where the applied ReplayGain shows: in the tooltip of "
                    + "the audio format in the status bar", "Only in the format’s tooltip")
            ]
        }
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "ReplayGain:")
        Layout.preferredWidth: root.comboWidth
        implicitWidth: modeComboBox.implicitWidth
        implicitHeight: modeComboBox.implicitHeight
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        endsGroup: true
        text: I18n.i18nc("@info ReplayGain: what it does", "ReplayGain evens out playback loudness.")
            + "\n" + I18n.i18nc("@info ReplayGain: where its gains come from",
                "Ferrous uses gain tags from a tagger such as rsgain.")
    }

    Preferences.GainSpinBox {
        id: gainSpinBox
        formSettings: root.settings
        settingKey: "replayGainPreampDb"
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Preamp:")
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        text: I18n.i18nc("@info ReplayGain preamp", "Added to every gain, tagged or not.")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox ReplayGain for a file without the gain tag "
            + "the mode takes", "Fallback gain:")
        Layout.preferredWidth: gainSpinBox.Layout.preferredWidth
        implicitWidth: gainSpinBox.implicitWidth
        implicitHeight: gainSpinBox.implicitHeight
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        endsGroup: true
        text: I18n.i18nc("@info ReplayGain fallback gain", "Used when the selected mode finds no usable gain tag.")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Show the applied gain:")
        Layout.preferredWidth: root.comboWidth
        implicitWidth: showComboBox.implicitWidth
        implicitHeight: showComboBox.implicitHeight
    }
}
