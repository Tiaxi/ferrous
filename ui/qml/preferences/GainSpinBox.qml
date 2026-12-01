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
    // Seven grid units, or what its widest value, "−15.0 dB", needs with a
    // character's room before the arrows, as at a large font: the style's
    // width left it some 3 px there at 24 pt.
    Layout.preferredWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 7, implicitWidth,
        widestGain.advanceWidth + gainMetrics.averageCharacterWidth
            + spinBox.leftPadding + spinBox.rightPadding))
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
    TextMetrics {
        id: widestGain
        font: spinBox.font
        text: spinBox.textFromValue(spinBox.from)
    }
    FontMetrics {
        id: gainMetrics
        font: spinBox.font
    }

    validator: RegularExpressionValidator {
        // The unit in any case: "-3 db" as well as "-3 dB".
        regularExpression: /\s*[-+−]?\d{0,2}([.,]\d?)?\s*([dD][bB])?\s*/
    }
}
