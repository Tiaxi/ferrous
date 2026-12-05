// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import "." as Preferences

// A page of Configure Ferrous: its title on the content edge, then a form
// with right-aligned labels. Their column is as wide on every page, from
// the widest label of them all, so the labels end and the fields start at
// one place as the pages change. A page taller than the dialog scrolls.
// The form takes the page's width: its labels beside the fields while the
// page has the room for both, above them when it has not, whatever the
// font, and while its fields' column holds what the page needs to read;
// help texts wrap to the fields' column. Its form keeps its height
// while the page is out of view, so Configure can open tall enough for
// every page.
ScrollView {
    id: root

    required property var uiPalette
    required property var settings
    property string title: ""
    // The rows of the form, with Kirigami.FormData.label set on each.
    default property alias formData: form.data

    // The page inset: 24 px at the sides, 16 px above the title.
    readonly property real pageSideInset: Kirigami.Units.gridUnit + Kirigami.Units.smallSpacing + 2
    readonly property real pageTopInset: Kirigami.Units.gridUnit - 2
    // The form's width: the page's, less its insets.
    readonly property real formWidth: root.measures.formWidth
    // The widest label of this page's form, in the font its labels are
    // drawn in. A row's own label counts, not whether it shows.
    readonly property real labelWidth: root.measures.labelWidth
    // The widest label of every page, which Configure gives each page.
    property real sharedLabelWidth: 0
    // The labels' column: as wide as on the other pages, or wider for a
    // label of this page's own, so the labels end where the other pages' do.
    readonly property real labelColumnWidth: root.measures.labelColumnWidth
    // What the form's rows need across, in its wide layout and its narrow.
    readonly property var formNeeds: root.measures.formNeeds
    // What a page's fields need to be read in their column beside the
    // labels, such as Library's paths, where that is more than they are
    // laid out at: in less, the labels go above them. Configure opens wide
    // enough for it, within its width limit or the page's wide layout
    // (PreferencesDialog), whichever is wider.
    property real fieldsReadingWidth: 0
    // That column's width. Not from the form's, which a scroll bar that
    // comes and goes with the layout narrows.
    readonly property real fieldsColumnWidth: root.measures.fieldsColumnWidth
    // The page's room besides the form: its insets, and a scroll bar.
    readonly property real chromeWidth: 2 * root.pageSideInset + root.ScrollBar.vertical.width
    // The page's width for the form's wide layout, and its narrowest: the
    // labels go above the fields, and only the widest field counts.
    readonly property real wideWidth: root.measures.wideWidth
    readonly property real minimumWidth: root.measures.minimumWidth
    // Its width with its help texts' lines whole (FormMeasures).
    readonly property real preferredWidth: root.measures.preferredWidth
    // The page's height with every row in view, whether or not it is.
    readonly property real wholeHeight: Math.ceil(pageContent.implicitHeight + root.topPadding + root.bottomPadding)
    // Where the room under the title starts, unscrolled: for what a page
    // shows in that room instead of a form.
    readonly property real bodyTop: root.topPadding + pageTitle.y + pageTitle.height + pageTitle.Layout.bottomMargin
    // The page's height besides its form's: its title, insets and padding,
    // the same on every page. Configure measures a page it has yet to make
    // from it (PageMeasure).
    readonly property real formChromeHeight: pageContent.implicitHeight - form.implicitHeight
        + root.topPadding + root.bottomPadding
    // The form's rows, which the page's measure stands for (PageMeasure).
    readonly property alias rows: form.rows

    // Its measures, as the form's rows give them.
    readonly property Preferences.FormMeasures measures: Preferences.FormMeasures {
        rows: form.rows
        pageWidth: root.width
        availableWidth: root.availableWidth
        chromeWidth: root.chromeWidth
        pageSideInset: root.pageSideInset
        sharedLabelWidth: root.sharedLabelWidth
        fieldsReadingWidth: root.fieldsReadingWidth
    }

    clip: true
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

    // Scrolls the control with the keyboard into view, no further than it
    // takes: Tab reaches the settings a long page has out of view, as at a
    // large font.
    function revealFocusedItem() {
        const item = root.Window.activeFocusItem
        if (!root.visible || !item) {
            return
        }
        let ancestor = item
        while (ancestor && ancestor !== pageContent) {
            ancestor = ancestor.parent
        }
        if (!ancestor) {
            return
        }
        const flickable = root.contentItem
        const place = item.mapToItem(pageContent, 0, 0, item.width, item.height)
        const top = Math.max(0, place.y - Kirigami.Units.smallSpacing)
        const bottom = place.y + place.height + Kirigami.Units.smallSpacing
        const end = Math.max(0, flickable.contentHeight - flickable.height)
        if (top < flickable.contentY) {
            flickable.contentY = top
        } else if (bottom > flickable.contentY + flickable.height) {
            flickable.contentY = Math.min(end, top, bottom - flickable.height)
        }
    }

    Connections {
        target: root.Window.window
        function onActiveFocusItemChanged() {
            root.revealFocusedItem()
        }
    }

    ColumnLayout {
        id: pageContent
        width: root.availableWidth
        spacing: 0

        Label {
            id: pageTitle
            objectName: "preferencesPageTitle"
            Layout.fillWidth: true
            Layout.leftMargin: root.pageSideInset
            Layout.rightMargin: root.pageSideInset
            Layout.topMargin: root.pageTopInset
            // 12 px, which keeps the rows about where the smaller title had
            // them, and every page whole in the window as it opens.
            Layout.bottomMargin: Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing
            textFormat: Text.PlainText
            text: root.title
            // A level 1 heading, as About's name and the other top-level
            // titles: 18 px with the default 10 pt font, over the groups'
            // semibold 13 px (at 15 px, only their x told the two ranks
            // apart).
            font.pointSize: root.uiPalette.headingPointSize(1)
            font.weight: Font.DemiBold
            color: root.uiPalette.text
            elide: Text.ElideRight
            Accessible.role: Accessible.Heading
        }

        Preferences.PreferencesForm {
            id: form
            // As wide as the page: its wide layout spreads the fields'
            // column to the page's edge, for the help texts to wrap in.
            // It has that layout while the labels and the fields fit side
            // by side, whatever the font, and the fields can be read there.
            wideMode: root.measures.wideMode
            labelColumnWidth: root.labelColumnWidth
            Layout.fillWidth: false
            Layout.preferredWidth: root.formWidth
            Layout.leftMargin: root.pageSideInset
            Layout.rightMargin: root.pageSideInset
            Layout.bottomMargin: root.pageTopInset
        }
    }
}
