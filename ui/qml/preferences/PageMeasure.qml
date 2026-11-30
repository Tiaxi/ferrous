// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import "." as Preferences

// What a Configure page would measure, before it is made: its labels'
// width, the widths it needs, and its height at this item's width, as
// PreferencesPage and its form would give them. Configure makes a page
// as it first shows (#734), and opens as large as its largest page (#585).
//
// The rows are the children, in the page's order, each standing for the
// page's row at the same place: the page's own help texts and group gaps,
// which measure themselves as on the page, and stand-ins (MeasureRow,
// MeasureCheckBox) for its controls, as large as the style draws them. A
// test checks each row against the page's. A child that is not a row says
// so with `formRow: false`.
Item {
    id: root

    visible: false
    Accessible.ignored: true

    // A page that has been made, for what every page has around its form:
    // its title, insets and scroll bar.
    property Item chrome: null
    // The controls the rows take their sizes from (MeasureProbes).
    property var probes: null
    required property var uiPalette
    property var settings: null
    // The widest label of every page, which Configure gives each page.
    property real sharedLabelWidth: 0

    readonly property var rows: {
        const rows = []
        const children = root.children
        for (let i = 0; i < children.length; ++i) {
            if (children[i].formRow !== false) {
                rows.push(children[i])
            }
        }
        return rows
    }
    // As the page's (PreferencesPage).
    readonly property real labelWidth: measures.labelWidth
    readonly property real wideWidth: measures.wideWidth
    readonly property real minimumWidth: measures.minimumWidth
    // The form's layout: labels beside the fields, or above them. A help
    // text reads it (FormHelpText.inWideForm).
    readonly property bool wideMode: measures.wideMode
    // The form's height: each shown row as tall as its label or its field,
    // with the form's spacing between, as the form's grid lays them out,
    // and its last row, which is empty.
    readonly property real formHeight: {
        const rows = root.rows
        const wide = root.wideMode
        const labelHeight = root.probes ? root.probes.labelHeight : 0
        let height = 0
        let count = 0
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const label = row.Kirigami.FormData.label || ""
            const labelled = label.trim().length > 0
            if (row.shown === false) {
                continue
            }
            const field = row.Layout.preferredHeight > 0 ? row.Layout.preferredHeight : row.implicitHeight
            const cell = field + row.Layout.topMargin + row.Layout.bottomMargin
            if (wide) {
                height += Math.ceil(label.length > 0
                    ? Math.max(cell, Math.max(labelHeight, field) + row.Layout.bottomMargin)
                    : cell)
                count += 1
            } else {
                if (labelled) {
                    height += Math.ceil(root._narrowLabelHeight(label, labelHeight)
                        + (i > 0 ? Kirigami.Units.largeSpacing * 2 : 0))
                    count += 1
                }
                height += Math.ceil(cell)
                count += 1
            }
        }
        return height + Kirigami.Units.smallSpacing * count
    }
    // The page's height with every row in view.
    readonly property real wholeHeight: root.chrome ? Math.ceil(root.chrome.formChromeHeight + root.formHeight) : 0

    // The width the form's grid gives `row`: the fields' column, up to the
    // row's maximum, for a row that fills it.
    function cellWidth(row) {
        let column = measures.formWidth
        if (root.wideMode && root.rows.some(function(item) {
            return (item.Kirigami.FormData.label || "").length > 0
        })) {
            column -= Math.ceil(measures.labelColumnWidth) + Kirigami.Units.largeSpacing
        }
        if (!row.Layout.fillWidth) {
            return row.implicitWidth
        }
        return row.Layout.maximumWidth > 0 ? Math.min(column, row.Layout.maximumWidth) : column
    }

    // A label's height above its field, on as many lines as it takes at
    // the form's width.
    function _narrowLabelHeight(label, fallback) {
        for (let i = 0; i < narrowLabels.count; ++i) {
            const item = narrowLabels.itemAt(i)
            if (item && item.label === label) {
                return item.implicitHeight
            }
        }
        return fallback
    }

    Component.onCompleted: {
        const rows = root.rows
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            row.width = Qt.binding(function() { return root.cellWidth(row) })
        }
    }

    Preferences.FormMeasures {
        id: measures
        rows: root.rows
        pageWidth: root.width
        // As the page's while it does not scroll: no padding.
        availableWidth: root.width
        chromeWidth: root.chrome ? root.chrome.chromeWidth : 0
        pageSideInset: root.chrome ? root.chrome.pageSideInset : 0
        sharedLabelWidth: root.sharedLabelWidth
    }

    // The labels above their fields, as the form draws them, while the
    // form has that layout. Not before the page has its width, at which
    // every form is narrow.
    Item {
        readonly property bool formRow: false

        Repeater {
            id: narrowLabels
            model: root.wideMode || root.width <= 0 ? [] : root.rows.map(function(row) {
                return row.Kirigami.FormData.label || ""
            }).filter(function(label) {
                return label.trim().length > 0
            })

            // As the form's label, in its font: the label is a Text too.
            Text {
                required property string modelData
                readonly property string label: modelData
                font: root.probes ? root.probes.labelFont : Kirigami.Theme.defaultFont
                width: measures.formWidth
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: modelData
            }
        }
    }
}
