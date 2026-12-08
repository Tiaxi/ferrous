// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami

// A menu item that shows, where a shortcut goes, the key that does the same
// in the view the menu was opened from: Enter plays the selected row, Delete
// removes it. An action's shortcut would take the key from the whole window
// (and Enter from the open menu), so the key is only shown here.
AppMenuItem {
    id: root

    // The key, as the menu shows a shortcut, such as "Enter" or "Del".
    property string keyHint: ""

    // Whether the hint shows, from the key alone and not from the hint's
    // own visibility, which is false while the menu is closed: the item is
    // as wide closed as open. A menu window takes its first size from the
    // closed menu, and on Wayland the compositor kept that size when the
    // menu changed it as it opened: the queue's menu first showed as an
    // empty strip.
    readonly property bool hintShown: root.keyHint.length > 0
    // The hint's room past the row: the hint, and what a shortcut adds
    // before it to keep its gap from the words (shortcutMargin). The row's
    // end, a small spacing, and the hint's own inset from the padding, as
    // much, cancel out.
    readonly property real hintSpace: root.hintShown
        ? hint.implicitWidth + root.shortcutMargin
        : 0

    // The text gives the hint room: it ends where the hint begins.
    rightPadding: root.padding + (root.mirrored ? 0 : root.hintSpace)
    leftPadding: root.padding + (root.mirrored ? root.hintSpace : 0)

    Accessible.description: root.keyHint

    Label {
        id: hint
        objectName: "menuKeyHint"
        visible: root.hintShown
        // Where Breeze puts a shortcut: a small spacing in from the padding.
        x: root.mirrored
            ? root.padding + Kirigami.Units.smallSpacing
            : root.width - root.padding - Kirigami.Units.smallSpacing - width
        y: root.topPadding + (root.availableHeight - height) / 2
        textFormat: Text.PlainText
        text: root.keyHint
        font: root.font
        color: root.pressed ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
    }
}
