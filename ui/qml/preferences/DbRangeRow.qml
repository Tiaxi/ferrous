// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0

// The Visualization page's dynamic range: a slider and its value in dB. It
// takes the column's width up to 18 grid units, scaled with the font, so
// that its value's larger text takes none of its track (270 px at 10 pt,
// it was 208 at 24 pt), and gives way before its value does, which always
// shows. The page's measure has one too, for its size (VisualizationMeasure).
RowLayout {
    id: root

    required property var uiPalette
    required property var settings

    Layout.fillWidth: true
    Layout.preferredWidth: Kirigami.Units.gridUnit * 12
    Layout.minimumWidth: Kirigami.Units.gridUnit * 6 + root.spacing + dbRangeValueLabel.Layout.minimumWidth
    Layout.maximumWidth: root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 18)
    // The ticks hang under the groove: 10 px from them to the next row.
    Layout.bottomMargin: Kirigami.Units.smallSpacing + 2
    spacing: Kirigami.Units.largeSpacing

    Slider {
        id: dbRangeSlider
        objectName: "dbRangeSlider"
        Layout.fillWidth: true
        Layout.minimumWidth: Kirigami.Units.gridUnit * 6
        from: 50
        to: 150
        stepSize: 1
        // One tick mark every 10 dB, not one a step.
        Kirigami.StyleHints.tickMarkStepSize: 10
        value: root.settings.value("dbRange")
        onMoved: root.settings.setValue("dbRange", Math.round(value))
        Accessible.name: I18n.i18nc("@label:slider", "Dynamic range")
    }

    Label {
        id: dbRangeValueLabel
        objectName: "dbRangeValueLabel"
        textFormat: Text.PlainText
        text: I18n.i18nc("@label:slider value in decibels", "%1 dB", Math.round(dbRangeSlider.value))
        font.features: root.uiPalette.tabularFigures
        Layout.minimumWidth: Math.ceil(dbRangeMetrics.advanceWidth)
        horizontalAlignment: Text.AlignRight

        TextMetrics {
            id: dbRangeMetrics
            font: dbRangeValueLabel.font
            text: I18n.i18nc("@label:slider value in decibels", "%1 dB", 150)
        }
    }
}
