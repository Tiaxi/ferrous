// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import Qt.labs.qmlmodels 1.0
import org.kde.kirigami 2.20 as Kirigami
import "../logic/ColorUtils.js" as ColorUtils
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
    // What each choice does, a short line under its words in the open
    // list, by the choice's index: for a choice the box's help would
    // otherwise explain, which the open list covers. None by default.
    property var descriptions: []
    // The palette, for the descriptions' secondary colour.
    property var uiPalette: null

    // The open list under the box, its rows as wide as the box and their
    // words where the box's are: its frame's padding stands out either
    // side (it was some 50 px narrower than a wide box, with its words
    // 10 px right of the box's).
    Binding {
        target: root.popup
        property: "x"
        // From the box's leading edge: its right where it is mirrored.
        value: root.mirrored ? root.width - root.popup.width + root.popup.rightPadding
                             : -root.popup.leftPadding
    }
    Binding {
        target: root.popup
        property: "width"
        value: Math.max(root.popup.implicitWidth,
            root.width + root.popup.leftPadding + root.popup.rightPadding)
    }

    // A row as the style's own combo box makes it, of the app's menu item,
    // which lays a row of words out as the style's does: its words at the
    // box's padding, and the choice's description, if it has one, under
    // them.
    Component {
        id: listRow

        AppMenuItem {
            id: row

            required property var model
            required property int index
            text: model[root.textRole]
            highlighted: root.highlightedIndex === index
            description: root.descriptions ? String(root.descriptions[row.index] || "") : ""
            // The highlighted row's fill as the style draws it: its
            // translucent background over the list's.
            readonly property color highlightFill: ColorUtils.drawnOver(
                row.background && row.background.color !== undefined
                    ? row.background.color : ColorUtils.withAlpha(Kirigami.Theme.highlightColor, 0.3),
                root.popup.background && root.popup.background.color !== undefined
                    ? root.popup.background.color : Kirigami.Theme.backgroundColor)
            // The secondary colour, and on the highlighted row lightened or
            // darkened to read as a selected row's secondary text does
            // (on Breeze Dark's highlight it was 4.4:1), still a step under
            // the words.
            descriptionColor: !root.uiPalette ? Kirigami.Theme.disabledTextColor
                : row.highlighted
                    ? root.uiPalette.readableOn(root.uiPalette.textSecondary, [row.highlightFill],
                                                root.uiPalette.rowSecondaryContrast)
                    : root.uiPalette.textSecondary
            // A step smaller than the words, 2 px under them, so that the
            // choice's name leads.
            descriptionPointSize: root.uiPalette ? root.uiPalette.smallPointSize : row.font.pointSize
            descriptionSpacing: Math.round(Kirigami.Units.smallSpacing / 2)
            // On the leading side, where the words start: the right where
            // the row is mirrored.
            leftPadding: row.mirrored ? row.padding : root.leftPadding - row.wordsX
            rightPadding: row.mirrored ? root.rightPadding - row.wordsX : row.padding
            verticalPadding: row.description.length > 0
                ? Kirigami.Units.mediumSpacing : Kirigami.Units.smallSpacing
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
