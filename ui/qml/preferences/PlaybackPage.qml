// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// The Playback page: ReplayGain, which plays tracks at a similar loudness
// from the gain tags in their files. Its other settings mean nothing while
// it is off, so they are disabled then, as General's title strip is for a
// viewer in the window.
Preferences.PreferencesPage {
    id: root

    title: I18n.i18nc("@title preferences page", "Playback")

    readonly property int replayGainMode: Math.max(0, Math.min(3,
        Number(root.settings.value("replayGainMode")) || 0))
    readonly property bool replayGainOn: root.replayGainMode > 0

    Components.DialogComboBox {
        id: modeComboBox
        objectName: "replayGainModeComboBox"
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "ReplayGain:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        model: [
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Off"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Track gain"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Album gain"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Auto")
        ]
        currentIndex: root.replayGainMode
        onActivated: function(index) { root.settings.setValue("replayGainMode", index) }
    }

    Components.FormHelpText {
        objectName: "replayGainHelp"
        uiPalette: root.uiPalette
        text: I18n.i18nc("@info", "Plays tracks at a similar loudness, using the gain tags in their files. "
            + "Album gain keeps the tracks of an album as loud as each other, as they were mastered. "
            + "Auto uses album gain, and track gain for tracks that shuffle picks. "
            + "Ferrous doesn’t measure files; a tagger such as rsgain adds the tags.")
    }

    Preferences.GainSpinBox {
        objectName: "replayGainPreampSpinBox"
        formSettings: root.settings
        settingKey: "replayGainPreampDb"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Preamp:")
        Accessible.name: I18n.i18nc("@label:spinbox", "Preamp")
    }

    Preferences.GainSpinBox {
        objectName: "replayGainUntaggedSpinBox"
        formSettings: root.settings
        settingKey: "replayGainUntaggedDb"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Files without gain tags:")
        Accessible.name: I18n.i18nc("@label:spinbox", "Files without gain tags")
    }

    Components.DialogComboBox {
        objectName: "replayGainShowComboBox"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Show the applied gain:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        model: [
            I18n.i18nc("@item:inlistbox where the applied ReplayGain shows", "In the status bar"),
            I18n.i18nc("@item:inlistbox where the applied ReplayGain shows", "Only in the tooltip")
        ]
        currentIndex: root.settings.value("showReplayGainInStatusBar") === false ? 1 : 0
        onActivated: function(index) { root.settings.setValue("showReplayGainInStatusBar", index === 0) }
    }
}
