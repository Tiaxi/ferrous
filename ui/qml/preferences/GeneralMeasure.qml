// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// The General page's measure (PageMeasure): its rows, in its order, with
// its labels and texts, for its size before it is made.
Preferences.PageMeasure {
    id: root

    Item {
        readonly property bool formRow: false

        Components.DialogComboBox {
            id: viewerComboBox
            model: [
                I18n.i18nc("@item:inlistbox viewer fullscreen", "Fill the window"),
                I18n.i18nc("@item:inlistbox viewer fullscreen", "Fill the screen")
            ]
        }
    }

    Preferences.MeasureRow {
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Fullscreen viewers:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        implicitWidth: viewerComboBox.implicitWidth
        implicitHeight: viewerComboBox.implicitHeight
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Show the title strip when the pointer moves")
    }

    Preferences.MeasureCheckBox {
        text: I18n.i18nc("@option:check", "Keep the display awake while playing fullscreen")
    }

    Components.FormGroupGap {
        uiPalette: root.uiPalette
    }

    Preferences.MeasureCheckBox {
        Kirigami.FormData.label: I18n.i18nc("@label", "Media controls:")
        text: I18n.i18nc("@option:check after the label Media controls",
            "Show Ferrous in Plasma and answer media keys")
    }

    Components.FormHelpText {
        uiPalette: root.uiPalette
        checkBox: root.probes ? root.probes.checkBox : null
        text: I18n.i18nc("@info", "Ferrous appears in Plasma’s media controls and answers the Play/Pause, "
            + "Previous, Next and Stop keys. The volume keys always set the system volume, not "
            + "Ferrous’s.")
    }
}
