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
                I18n.i18nc("@item:inlistbox where the applied ReplayGain shows", "Only in the tooltip")
            ]
        }
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "ReplayGain:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        implicitWidth: modeComboBox.implicitWidth
        implicitHeight: modeComboBox.implicitHeight
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        text: I18n.i18nc("@info", "Plays tracks at a similar loudness, using the gain tags in their files. "
            + "Album gain keeps the tracks of an album as loud as each other, as they were mastered. "
            + "Auto uses album gain, and track gain for tracks that shuffle picks. "
            + "Ferrous doesn’t measure files; a tagger such as rsgain adds the tags.")
    }

    Preferences.GainSpinBox {
        id: gainSpinBox
        formSettings: root.settings
        settingKey: "replayGainPreampDb"
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Preamp:")
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Files without gain tags:")
        Layout.preferredWidth: gainSpinBox.Layout.preferredWidth
        implicitWidth: gainSpinBox.implicitWidth
        implicitHeight: gainSpinBox.implicitHeight
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Show the applied gain:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        implicitWidth: showComboBox.implicitWidth
        implicitHeight: showComboBox.implicitHeight
    }
}
