// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import "../logic/BreakableText.js" as BreakableText

// A message the user may select and copy, such as a system error, that
// wraps as MessageLabel's does: its lines break inside a path only between
// folders, and never inside the error's code. Set `message`, not `text`.
// Copy, from the keyboard or the context menu, copies the message as it
// is, without the characters that only shape its lines; so does its
// accessible name.
TextArea {
    id: root

    property string message: ""

    // The message as shown at the item's width, set as the width changes
    // (see MessageLabel). A new text drops the selection, which goes first:
    // the style warns of a selection the text no longer has.
    function updateText() {
        root.deselect()
        root.text = BreakableText.breakableMessage(root.message, function(name) {
            return messageMetrics.advanceWidth(name) <= root.width
        })
    }

    // Copies the selection as it reads.
    function copy() {
        if (root.selectionStart === root.selectionEnd) {
            return
        }
        clipboardText.text = BreakableText.plainText(root.selectedText)
        clipboardText.selectAll()
        clipboardText.copy()
        clipboardText.text = ""
    }

    readOnly: true
    selectByMouse: true
    textFormat: TextEdit.PlainText
    wrapMode: TextEdit.Wrap
    // Plain text on the window, at the text's edge, as a label is.
    padding: 0
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    background: null
    Accessible.name: root.message

    onMessageChanged: root.updateText()
    onWidthChanged: root.updateText()
    onFontChanged: root.updateText()
    Component.onCompleted: root.updateText()

    Keys.onPressed: event => {
        if (event.matches(StandardKey.Copy)) {
            root.copy()
            event.accepted = true
        }
    }

    FontMetrics {
        id: messageMetrics
        font: root.font
    }

    // Holds the text Copy puts on the clipboard.
    TextEdit {
        id: clipboardText
        visible: false
        textFormat: TextEdit.PlainText
    }
}
