// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQml.Models
import Qt.labs.platform as Platform

// A menu of the Global Menu (GlobalMenuBar), made from a menu of the
// window's menu bar, `source`: its title, and an item for each of its
// items, separators and headings (GlobalMenuItem).
Platform.Menu {
    id: root

    // The window's Menu.
    property var source: null

    title: root.source !== null ? root.source.title : ""
    enabled: root.source === null || root.source.enabled

    // A native group for each exclusive group of the menu's actions, whose
    // items show as radios, as the window's do.
    property var radioGroups: []

    function radioGroupFor(actionGroup) {
        if (actionGroup === null)
            return null
        for (const pair of root.radioGroups) {
            if (pair.actionGroup === actionGroup)
                return pair.group
        }
        const group = radioGroupComponent.createObject(root)
        root.radioGroups.push({ actionGroup: actionGroup, group: group })
        return group
    }

    readonly property Component radioGroupComponent: Component {
        Platform.MenuItemGroup {
            exclusive: true
        }
    }

    // The items, once the menu is in its menu bar. A native item takes its
    // handle from its menu's: added before, a menu and its items had the
    // widgets' fallback handles, and the menu bar then gave the menu a
    // DBusMenu handle of its own and kept the items' (Qt.labs.platform), so
    // that Qt's DBusMenu took a widget item for one of its own and crashed.
    readonly property Instantiator itemMaker: Instantiator {
        active: root.menuBar !== null
        model: root.source !== null ? root.source.count : 0

        delegate: GlobalMenuItem {
            id: item

            required property int index

            source: root.source !== null ? root.source.itemAt(item.index) : null
            group: root.radioGroupFor(item.sourceRadioGroup)
        }

        onObjectAdded: (index, item) => root.insertItem(index, item)
        onObjectRemoved: (index, item) => root.removeItem(item)
    }
}
