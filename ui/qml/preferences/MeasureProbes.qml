// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami

// The controls the page measures (PageMeasure) take their sizes from: one of
// each that every page has, drawn by the style in the dialog's font, for
// the pages Configure has yet to make. A check box is as wide as its text,
// as laid out (not its font's advance, which a glyph's overhang passes),
// and the style's room around it, which this one gives.
Item {
    id: root

    visible: false
    Accessible.ignored: true

    // A check box, as the style draws one: as tall as any, and where a help
    // text under one starts (FormHelpText.checkBox).
    readonly property alias checkBox: checkBox
    // A check box's width besides its text's (MeasureCheckBox).
    readonly property real checkBoxPadding: checkBox.implicitWidth - checkBoxText.implicitWidth
    // A form label's height on a line of its own, and its font.
    readonly property real labelHeight: label.implicitHeight
    readonly property font labelFont: label.font

    CheckBox {
        id: checkBox
        text: "X"
    }

    // The check box's text, laid out as the check box lays it out.
    Text {
        id: checkBoxText
        font: checkBox.font
        textFormat: Text.PlainText
        text: checkBox.text
    }

    // As the form's labels (PreferencesForm).
    Kirigami.Heading {
        id: label
        level: 5
        textFormat: Text.PlainText
        text: "X"
    }
}
