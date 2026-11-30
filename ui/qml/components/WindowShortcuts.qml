// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQml.Models 2.15

// The keys of the window's ShortcutActions, all their bindings: Ctrl+O and
// the Open key of Open, an alternate set in KDE's Shortcuts settings, and
// the shortcuts the user gave an action. Each key has this one owner in
// the window; the actions take none themselves (ShortcutAction).
Item {
    id: root

    property var actions: []

    Instantiator {
        model: root.actions

        delegate: Shortcut {
            required property var modelData
            sequences: modelData.keyBindings
            context: Qt.WindowShortcut
            enabled: modelData.enabled
            onActivated: modelData.trigger()
        }
    }
}
