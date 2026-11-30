// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import Qt.labs.qmlmodels 1.0
import "../logic/KeyUtils.js" as KeyUtils

// A combo box of a dialog. Closed and not editable, it leaves Enter to the
// dialog's default button, as a combo box of a KDE dialog does: the style's
// takes the key itself. Its open list, and an editable box's text, still
// take Enter first. The dialog's content provides handleDialogEnter(event,
// focusItem); see DialogButtons.handleEnter.
//
// Its list's rows are made as the list first opens. The style's list makes
// a menu item for every row with the box, each about half a millisecond,
// and Configure makes all its pages, with eight of these, before its first
// frame (#734). Until then each row is an empty item: the box takes its
// text, its count and its size from the model, not from the rows.
ComboBox {
    id: root

    // Whether the list has opened, so that its rows are the style's.
    property bool _listUsed: false

    // A row as the style's own combo box makes it, of the app's menu item,
    // which lays a row of words out as the style's does.
    Component {
        id: listRow

        AppMenuItem {
            required property var model
            required property int index
            text: model[root.textRole]
            highlighted: root.highlightedIndex === index
        }
    }

    Component {
        id: unusedRow

        Item {}
    }

    // A chooser, not the row itself: a new delegate makes the model take
    // every row away before it adds them again, and the box loses its
    // current row on the way; a chooser's choice changes the rows in place.
    delegate: DelegateChooser {
        DelegateChoice {
            delegate: root._listUsed ? listRow : unusedRow
        }
    }

    Connections {
        target: root.popup
        enabled: !root._listUsed

        function onAboutToShow() {
            root._listUsed = true
        }
    }

    Keys.onPressed: function(event) {
        if (!KeyUtils.isEnter(event) || root.editable || (root.popup && root.popup.visible)) {
            return
        }
        for (let item = root.parent; item; item = item.parent) {
            if (typeof item.handleDialogEnter === "function") {
                item.handleDialogEnter(event, root)
                return
            }
        }
    }
}
