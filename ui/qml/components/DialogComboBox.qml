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
// Make the menu items as the list first opens. Where the style makes
// rows with the box, each is an empty item until then, saving about half
// a millisecond per row as Configure opens (#734). The box takes its
// text, count and size from the model.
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
    // How far the open list reaches from the box's leading edge where its
    // rows have descriptions, which can make it wider than the box: its
    // widest row, and the list's padding past it, as the style's list is
    // as wide as its widest row. A window narrower than that moves the
    // list off the box's edge (at 24 pt ReplayGain's modes were 5 px left
    // of their box). 0 for a list of words alone, as wide as its box.
    readonly property real listReach: {
        let widest = 0
        for (let i = 0; i < listProbes.count; ++i) {
            const probe = listProbes.itemAt(i)
            widest = Math.max(widest, probe ? probe.implicitWidth : 0)
        }
        return widest > 0 ? Math.ceil(widest + (root.popup ? root.popup.rightPadding : 0)) : 0
    }

    // A row as the list makes it, each, for listReach, while the list's
    // own rows are yet to be made.
    Item {
        visible: false

        Repeater {
            id: listProbes
            model: root.descriptions && root.descriptions.length > 0 ? root.count : 0

            AppMenuItem {
                id: probe

                required property int index
                visible: false
                text: root.textAt(probe.index)
                description: String(root.descriptions[probe.index] || "")
                descriptionPointSize: root.uiPalette ? root.uiPalette.smallPointSize : probe.font.pointSize
                descriptionSpacing: Math.round(Kirigami.Units.smallSpacing / 2)
                leftPadding: probe.mirrored ? probe.padding : root.leftPadding - probe.wordsX
                rightPadding: probe.mirrored ? root.rightPadding - probe.wordsX : probe.padding
                Accessible.ignored: true
            }
        }
    }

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
            // The style can give the list the delegates directly. Then
            // the menu never sizes them, and a short choice takes clicks
            // only as far as its own implicit width (#1142).
            width: ListView.view ? ListView.view.width : implicitWidth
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
