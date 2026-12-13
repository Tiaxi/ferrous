// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "../logic/PlainText.js" as PlainText

// A tooltip of the style's that shows its text as it is, never as markup.
// Set message and, for a layout of your own, plainContent. The style's
// label can keep following text even after its content item is replaced.
ToolTip {
    id: root

    property string message: ""

    // The longest line before the text wraps: the style's 14 grid units,
    // of the tooltip's own font rather than the platform's, so that it
    // grows with the window's font (at 24 pt, the style's limit of the
    // platform's 10 pt font broke "Last.fm: 1:00 to scrobble" after "to").
    // A grid unit is a line of the font, made even, as Kirigami's is.
    readonly property real maxLineWidth: 14 * 2 * Math.ceil(lineMetrics.height / 2)

    FontMetrics {
        id: lineMetrics
        font: root.font
    }

    // The style's label, wrapping at maxLineWidth, and plain: the text of
    // the tooltip as it is (the style's strips what looks like a mnemonic
    // "&" from it, as from a file name).
    property Item plainContent: Item {
        implicitWidth: Math.min(root.maxLineWidth, label.contentWidth)
        implicitHeight: label.implicitHeight

        Label {
            id: label
            objectName: "plainToolTipLabel"
            textFormat: Text.PlainText
            text: root.text
            // Wrap rather than WordWrap, as the style's: a long path still
            // wraps.
            wrapMode: Text.Wrap
            font: root.font
            color: Kirigami.Theme.textColor
            Kirigami.Theme.colorSet: root.Kirigami.Theme.colorSet
            onLineLaidOut: (line) => {
                if (line.implicitWidth > root.maxLineWidth) {
                    line.width = root.maxLineWidth
                }
            }
        }
    }

    Component.onCompleted: {
        // Make the original label plain while it is still reachable and
        // before either label sees the message (#1141).
        PlainText.apply(root.contentItem)
        root.contentItem = root.plainContent
        root.text = Qt.binding(() => root.message)
    }
}
