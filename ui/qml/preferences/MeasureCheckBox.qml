// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import "." as Preferences

// A check box's row in a page measure: as large as the style draws a check
// box with `text`.
Preferences.MeasureRow {
    id: root

    property string text: ""

    implicitWidth: root.probes ? root.probes.checkBoxPadding + label.implicitWidth : 0
    implicitHeight: root.probes ? root.probes.checkBox.implicitHeight : 0

    // The text, laid out as the check box lays it out.
    Text {
        id: label
        visible: false
        font: root.probes ? root.probes.checkBox.font : Qt.application.font
        textFormat: Text.PlainText
        text: root.text
    }
}
