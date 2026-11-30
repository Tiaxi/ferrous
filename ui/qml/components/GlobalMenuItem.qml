// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T
import Qt.labs.platform as Platform

// An item of the Global Menu's menus (GlobalMenuBar), made from an item of
// the window's own menu, `source`, which it follows: its words with their
// mnemonic, glyph, shortcut, check mark, and whether it can be picked.
// Picking it does what picking that item does. A separator stays one, and
// a heading (MenuHeading) is its words, which cannot be picked: DBusMenu
// has no headings.
Platform.MenuItem {
    id: root

    // The window's menu item or separator.
    property Item source: null

    readonly property bool sourceIsItem: root.source !== null && root.source instanceof T.MenuItem
    readonly property bool sourceIsHeading: root.sourceIsItem && root.source.isHeading === true
    readonly property var sourceAction: root.sourceIsItem ? root.source.action : null
    // The exclusive group of the item's action, whose items the native menu
    // shows as radios, as the window's does: found as the controls style
    // finds them.
    readonly property var sourceRadioGroup: root.sourceAction !== null
        && root.sourceAction.T.ActionGroup.group !== null
        && root.sourceAction.T.ActionGroup.group.exclusive
        ? root.sourceAction.T.ActionGroup.group
        : null

    separator: root.source !== null && !root.sourceIsItem
    text: root.sourceIsItem ? root.source.text : ""
    icon.name: root.sourceIsItem && !root.sourceIsHeading ? root.source.icon.name : ""
    icon.source: root.sourceIsItem && !root.sourceIsHeading ? root.source.icon.source : ""
    enabled: root.sourceIsItem && !root.sourceIsHeading && root.source.enabled
    checkable: root.sourceIsItem && root.source.checkable
    checked: root.sourceCheck()
    // A ShortcutAction's first binding, as its window item shows it, or a
    // plain action's own.
    shortcut: root.sourceAction === null ? ""
        : root.sourceAction.primaryKeyBinding !== undefined ? root.sourceAction.primaryKeyBinding
        : root.sourceAction.shortcut !== undefined ? root.sourceAction.shortcut
        : ""

    function sourceCheck() {
        return root.sourceIsItem && root.source.checked
    }

    onTriggered: {
        // An item the window's menu could not pick does nothing: a native
        // menu passes on a pick of an item it shows off.
        if (root.enabled) {
            if (root.sourceAction !== null)
                root.sourceAction.trigger(root.source)
            else
                root.source.triggered()
        }
        // The native item turned its own mark as it was picked; it follows
        // the window's item again, which follows what the pick did.
        root.checked = Qt.binding(root.sourceCheck)
    }
}
