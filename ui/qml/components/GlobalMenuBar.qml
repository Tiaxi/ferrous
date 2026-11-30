// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQml.Models
import Qt.labs.platform as Platform

// The window's menus as a native menu bar, which Qt exports over DBusMenu
// to Plasma's Global Menu (GlobalMenu.h), as KDE's apps export theirs.
//
// Made from the window's own menu bar, `source`, menu for menu
// (GlobalMenuBarMenu) and item for item (GlobalMenuItem), so the two have
// one source: the same actions, with their words, shortcuts, check marks
// and whether they can act, and the items that follow what they act on,
// such as Play's and Pause's words. The window's bar stays as it is, for
// the keyboard and screen readers while it shows, and is hidden while this
// one takes the menus (Main.qml).
//
// Its items show their shortcuts in the native menu, but must not take the
// keys: the window's shortcuts do (WindowShortcuts). A native item takes
// its shortcut in the window that its QObject parents lead to; the main
// window makes this menu bar with no parent, so the items' shortcuts are
// in no window and never match. Under the window, each key would have two owners, and Qt would
// trigger neither.
Platform.MenuBar {
    id: root

    // The window's MenuBar.
    property var source: null

    readonly property Instantiator menuMaker: Instantiator {
        model: root.source !== null ? root.source.menus : []

        delegate: GlobalMenuBarMenu {
            required property var modelData

            source: modelData
        }

        onObjectAdded: (index, menu) => root.insertMenu(index, menu)
        onObjectRemoved: (index, menu) => root.removeMenu(menu)
    }
}
