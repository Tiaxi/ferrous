// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import "." as Preferences

// A check box's row in a page measure: as large as the style draws a check
// box with `text`.
Preferences.MeasureRow {
    id: root

    property string text: ""

    implicitWidth: root.probes ? root.probes.checkBoxWidth(root.text) : 0
    implicitHeight: root.probes ? root.probes.checkBox.implicitHeight : 0
}
