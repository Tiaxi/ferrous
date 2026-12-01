// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import "../logic/FormatUtils.js" as FormatUtils

// A gain in dB, -15 to +15 in 0.5 dB steps, which it holds in half
// decibels: "−6.5 dB". It takes the text typed with either separator and
// with or without its unit. The Playback page's, and its measure's
// (PlaybackMeasure).
SpinBox {
    id: spinBox

    required property var formSettings
    required property string settingKey

    from: -30
    to: 30
    stepSize: 1
    editable: true
    Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 7, implicitWidth)
    value: Math.round((Number(spinBox.formSettings.value(spinBox.settingKey)) || 0) * 2)
    onValueModified: spinBox.formSettings.setValue(spinBox.settingKey, spinBox.value / 2)
    textFromValue: function(value) {
        return FormatUtils.formatGainDb(value / 2)
    }
    valueFromText: function(text) {
        const number = String(text).replace("−", "-").replace(",", ".")
            .replace(/[^-+0-9.]/g, "")
        const db = parseFloat(number)
        return isFinite(db) ? Math.round(db * 2) : spinBox.value
    }
    validator: RegularExpressionValidator {
        // The unit in any case: "-3 db" as well as "-3 dB".
        regularExpression: /\s*[-+−]?\d{0,2}([.,]\d?)?\s*([dD][bB])?\s*/
    }
}
