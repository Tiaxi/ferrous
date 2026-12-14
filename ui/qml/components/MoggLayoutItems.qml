// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQml.Models
import QtQuick.Controls
import FerrousUi 1.0
import "." as Components

Instantiator {
    id: root
    required property var uiBridge
    required property Menu targetMenu
    model: root.uiBridge.moggLayoutAvailable ? 3 : 0
    delegate: Components.AppMenuItem {
        required property int index
        enabled: index !== 0
        checkable: enabled
        autoExclusive: enabled
        checked: index === 1 ? !root.uiBridge.automaticMoggLayout
            : index === 2 && root.uiBridge.automaticMoggLayout
        text: index === 0 ? I18n.i18nc("@title:menu", "MOGG Channel Layout")
            : index === 1 ? I18n.i18nc("@item:inmenu MOGG channel layout", "Independent Channels")
            : I18n.i18nc("@item:inmenu MOGG channel layout", "Automatic")
        onTriggered: root.uiBridge.setAutomaticMoggLayout(index === 2)
    }
    onObjectAdded: (index, item) => root.targetMenu.addItem(item)
    onObjectRemoved: (index, item) => root.targetMenu.removeItem(item)
}
