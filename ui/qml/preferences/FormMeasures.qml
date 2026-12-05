// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami

// What a Configure page's form needs across, from its rows, and the layout
// it takes at a width: one place for a page that has been made and for the
// measure of one that hasn't (PageMeasure), so the two agree. A row is an
// item with Kirigami.FormData.label and the Layout properties the form
// reads; a help text marks itself with `formHelpText`.
QtObject {
    id: root

    // The form's rows, in order.
    property var rows: []
    // The page's width, and its room inside its padding.
    property real pageWidth: 0
    property real availableWidth: 0
    // The page's room besides the form: its insets, and a scroll bar.
    property real chromeWidth: 0
    property real pageSideInset: 0
    // The widest label of every page, which Configure gives each page.
    property real sharedLabelWidth: 0
    // What the page's fields need to be read beside the labels; see
    // PreferencesPage.fieldsReadingWidth.
    property real fieldsReadingWidth: 0

    // The widest label of the form, in the font its labels are drawn in. A
    // row's own label counts, not whether it shows.
    readonly property real labelWidth: {
        let labels = 0
        const rows = root.rows
        for (let i = 0; i < rows.length; ++i) {
            const label = rows[i].Kirigami.FormData.label
            if (label && label.trim().length > 0) {
                labels = Math.max(labels, root.labelMetrics.advanceWidth(label))
            }
        }
        return labels
    }
    // The labels' column: as wide as on the other pages, or wider for a
    // label of this page's own, so the labels end where the other pages' do.
    readonly property real labelColumnWidth: Math.max(root.labelWidth, root.sharedLabelWidth)
    // What the form's rows need across. The labels' column, and the
    // fields': the widest field as it would be laid out, and at its
    // narrowest; a help text wraps, from about 20 characters. A row's own
    // layout counts, not whether it shows.
    readonly property var formNeeds: {
        let fields = 0
        let narrowest = 0
        const rows = root.rows
        for (let i = 0; i < rows.length; ++i) {
            const item = rows[i]
            if (item.formHelpText === true) {
                fields = Math.max(fields, item.indent + item.minimumTextWidth)
                continue
            }
            const preferred = item.Layout.preferredWidth > 0 ? item.Layout.preferredWidth : item.implicitWidth
            fields = Math.max(fields, item.Layout.minimumWidth,
                item.Layout.maximumWidth > 0 ? Math.min(preferred, item.Layout.maximumWidth) : preferred)
            narrowest = Math.max(narrowest, item.Layout.minimumWidth,
                item.Layout.fillWidth ? 0 : preferred)
        }
        return {
            wide: Math.ceil(root.labelColumnWidth) + Kirigami.Units.largeSpacing + Math.ceil(fields),
            narrow: Math.ceil(narrowest)
        }
    }
    // The form's width: the page's room, less its insets.
    readonly property real formWidth: Math.max(0, root.availableWidth - 2 * root.pageSideInset)
    // The fields' column beside the labels. Not from the form's width,
    // which a scroll bar that comes and goes with the layout narrows.
    readonly property real fieldsColumnWidth: root.pageWidth - 2 * root.pageSideInset
        - Math.ceil(root.labelColumnWidth) - Kirigami.Units.largeSpacing
    // The page's width for the form's wide layout, with the fields' column
    // wide enough to read them in, and its narrowest: the labels go above
    // the fields, and only the widest field counts.
    readonly property real wideWidth: Math.ceil(Math.max(root.chromeWidth + root.formNeeds.wide,
        2 * root.pageSideInset + Math.ceil(root.labelColumnWidth) + Kirigami.Units.largeSpacing
            + root.fieldsReadingWidth))
    readonly property real minimumWidth: Math.ceil(root.chromeWidth + root.formNeeds.narrow)
    // The page's width for its wide layout with every help text that is
    // set a sentence a line whole (FormHelpText.keptLinesWidth), which
    // Configure opens at where it can.
    readonly property real preferredWidth: {
        let lines = 0
        const rows = root.rows
        for (let i = 0; i < rows.length; ++i) {
            if (rows[i].formHelpText === true) {
                lines = Math.max(lines, rows[i].keptLinesWidth)
            }
        }
        // In the form's width, which leaves room for a scroll bar, as the
        // wide layout's does.
        return Math.ceil(Math.max(root.wideWidth, lines > 0
            ? root.chromeWidth + Math.ceil(root.labelColumnWidth) + Kirigami.Units.largeSpacing + Math.ceil(lines)
            : 0))
    }
    // Labels beside the fields while the page has the room for both and
    // its fields' column holds what the page needs to read.
    readonly property bool wideMode: root.formWidth >= root.formNeeds.wide
        && root.fieldsColumnWidth >= root.fieldsReadingWidth

    property FontMetrics labelMetrics: FontMetrics {
        font: Kirigami.Theme.defaultFont
    }
}
