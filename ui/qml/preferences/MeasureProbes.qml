// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami

// The controls the page measures (PageMeasure) take their sizes from: one of
// each that every page has, drawn by the style in the dialog's font, for
// the pages Configure has yet to make. A check box is as wide as its text
// and the style's room around it, which this one gives.
Item {
    id: root

    visible: false
    Accessible.ignored: true

    // A check box, as the style draws one: as tall as any, and where a help
    // text under one starts (FormHelpText.checkBox).
    readonly property alias checkBox: checkBox
    // A form label's height on a line of its own, and its font.
    readonly property real labelHeight: label.implicitHeight
    readonly property font labelFont: label.font

    // The width of a check box with `text`.
    function checkBoxWidth(text) {
        // The binding follows the font: advanceWidth() is a function, which
        // it cannot follow.
        checkBoxMetrics.font
        return checkBox.implicitWidth - checkBoxMetrics.advanceWidth(checkBox.text)
            + checkBoxMetrics.advanceWidth(text)
    }

    CheckBox {
        id: checkBox
        text: "X"
    }

    FontMetrics {
        id: checkBoxMetrics
        font: checkBox.font
    }

    // As the form's labels (PreferencesForm).
    Kirigami.Heading {
        id: label
        level: 5
        textFormat: Text.PlainText
        text: "X"
    }
}
