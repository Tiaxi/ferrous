// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// Audio output and ReplayGain, which plays tracks at a similar loudness
// from the gain tags in their files. Its other settings mean nothing while
// it is off, so they are disabled then, as General's title strip is for a
// viewer in the window, and the help under them stays readable: three
// groups, the mode with what ReplayGain does, the two gains with what they
// are for, and where the applied gain shows.
Preferences.PreferencesPage {
    id: root

    title: I18n.i18nc("@title preferences page", "Playback")

    readonly property int replayGainMode: Math.max(0, Math.min(3,
        Number(root.settings.value("replayGainMode")) || 0))
    readonly property bool replayGainOn: root.replayGainMode > 0
    // The combo boxes' one width in the form: 11 grid units, or what the
    // wider of them needs for its options, as at a large font (each took
    // its own there, two ragged widths in one column).
    readonly property real comboWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 11,
        modeComboBox.implicitWidth, showComboBox.implicitWidth))

    Components.DialogComboBox {
        id: outputBox
        objectName: "audioOutputComboBox"
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Audio output:")
        uiPalette: root.uiPalette
        Layout.preferredWidth: root.comboWidth
        Layout.fillWidth: true
        textRole: "label"
        model: {
            const devices = root.settings.audioDevices
            const rows = [{ id: "", name: "", label: I18n.i18nc("@item:inlistbox audio output", "System default") }]
            for (const device of devices) {
                const duplicate = devices.some(other => other.name === device.name && other.id !== device.id)
                const label = duplicate
                    ? I18n.i18nc("@item:inlistbox %1 device name, %2 identifier", "%1 (%2)", device.name, device.id)
                    : device.name
                rows.push({ id: device.id, name: device.name, label: label })
            }
            if (root.settings.outputMissing) {
                const name = root.settings.outputName
                rows.push({ id: root.settings.outputId, name: name,
                    label: I18n.i18nc("@item:inlistbox audio output", "%1 (unavailable)", name) })
            }
            return rows
        }
        // Resolve against the installed model. The combo box resets its
        // index as it takes a new model, even if the same ID is present.
        currentIndex: model.findIndex(device => device.id === root.settings.outputId)
        onActivated: function(index) {
            const device = model[index]
            root.settings.pendingOutputName = device.name
            root.settings.setValue("audioOutputId", device.id)
        }
        Components.PlainToolTip {
            visible: outputBox.hovered && !outputBox.popup.visible
            message: outputBox.displayText
            delay: Kirigami.Units.toolTipDelay
        }
    }

    CheckBox {
        objectName: "pauseOnOutputDisconnectCheckBox"
        text: I18n.i18nc("@option:check", "Pause when the selected device disconnects")
        enabled: root.settings.outputId !== ""
        checked: root.settings.value("pauseOnOutputDisconnect")
        onToggled: root.settings.setValue("pauseOnOutputDisconnect", checked)
    }

    Components.FormHelpText {
        objectName: "audioOutputHelp"
        uiPalette: root.uiPalette
        endsGroup: true
        text: root.settings.outputHelp
    }

    // Each mode says what it does in the open list, which covers the help
    // under the box (the modes' rules were there, hidden while choosing).
    Components.DialogComboBox {
        id: modeComboBox
        objectName: "replayGainModeComboBox"
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "ReplayGain:")
        Layout.preferredWidth: root.comboWidth
        uiPalette: root.uiPalette
        model: [
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Off"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Track gain"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Album gain"),
            I18n.i18nc("@item:inlistbox ReplayGain mode", "Auto")
        ]
        descriptions: [
            I18n.i18nc("@item:inlistbox what ReplayGain mode Off does", "Plays the files as they are"),
            I18n.i18nc("@item:inlistbox what ReplayGain mode Track gain does",
                "Plays each track at a similar loudness"),
            I18n.i18nc("@item:inlistbox what ReplayGain mode Album gain does",
                "Levels each album and keeps its tracks’ differences"),
            I18n.i18nc("@item:inlistbox what ReplayGain mode Auto does",
                "Album gain, or track gain when shuffle picks the track")
        ]
        currentIndex: root.replayGainMode
        onActivated: function(index) { root.settings.setValue("replayGainMode", index) }
    }

    // What ReplayGain does, then where its gains come from, a sentence a
    // line (it started with the tags, and its second sentence broke with
    // its "A" left at the end of the first line), with the modes, so that
    // it stays readable while ReplayGain is off and the gains under it
    // are not (under them, it stood bright between their disabled rows).
    Components.FormHelpText {
        objectName: "replayGainHelp"
        uiPalette: root.uiPalette
        endsGroup: true
        text: I18n.i18nc("@info ReplayGain: what it does", "ReplayGain evens out playback loudness.")
            + "\n" + I18n.i18nc("@info ReplayGain: where its gains come from",
                "Ferrous uses gain tags from a tagger such as rsgain.")
    }

    // The two gains as a pair, the fallback first and then the preamp,
    // which is added to it as to any gain, with what each is for under
    // them both: Preamp's help stood between them, and the fallback stood
    // alone over "Show the applied gain". The fallback is named as a gain,
    // not by the files that take it: Track gain also takes it for a file
    // with an album gain alone, which "Files without gain tags" said
    // otherwise.
    Preferences.GainSpinBox {
        objectName: "replayGainFallbackSpinBox"
        formSettings: root.settings
        settingKey: "replayGainUntaggedDb"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox ReplayGain for a file without the gain tag "
            + "the mode takes", "Fallback gain:")
        Accessible.name: I18n.i18nc("@label:spinbox ReplayGain for a file without the gain tag "
            + "the mode takes", "Fallback gain")
    }

    Preferences.GainSpinBox {
        objectName: "replayGainPreampSpinBox"
        formSettings: root.settings
        settingKey: "replayGainPreampDb"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:spinbox", "Preamp:")
        Accessible.name: I18n.i18nc("@label:spinbox", "Preamp")
    }

    // A sentence a line, each naming its gain, as they stand in the
    // fields' order. Where the gain shows is a group of its own: the help
    // leaves the room before it. It stays readable, in the secondary
    // colour, while ReplayGain is off and the gains are disabled: it helps
    // decide whether to turn ReplayGain on (in the disabled ink it was the
    // dimmest text on the page).
    Components.FormHelpText {
        objectName: "replayGainGainsHelp"
        uiPalette: root.uiPalette
        endsGroup: true
        text: I18n.i18nc("@info ReplayGain fallback gain",
                "Fallback gain is used when the mode finds no usable gain tag.")
            + "\n" + I18n.i18nc("@info ReplayGain preamp", "Preamp is added to every gain, including the fallback.")
    }

    Components.DialogComboBox {
        id: showComboBox
        objectName: "replayGainShowComboBox"
        enabled: root.replayGainOn
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Show the applied gain:")
        Layout.preferredWidth: root.comboWidth
        model: [
            I18n.i18nc("@item:inlistbox where the applied ReplayGain shows", "In the status bar"),
            I18n.i18nc("@item:inlistbox where the applied ReplayGain shows: in the tooltip of "
                + "the audio format in the status bar", "Only in the format’s tooltip")
        ]
        currentIndex: root.settings.value("showReplayGainInStatusBar") === false ? 1 : 0
        onActivated: function(index) { root.settings.setValue("showReplayGainInStatusBar", index === 0) }
    }
}
