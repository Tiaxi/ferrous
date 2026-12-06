// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../logic/BreakableText.js" as BreakableText

// The whole of the tag editor's last status, such as each file a save
// could not write, in a window of its own over the editor: the editor's
// summary, semibold, the lead, then each section of the details, what
// failed first, its heading over its files, each file 16 px in, the lines
// it wraps to under its own start (it was the plain text, every line at
// the heading's x past the first). The headings of what failed and what
// succeeded are semibold, one label style, and their colour says which:
// the negative colour, or the text's (what succeeded was regular and
// secondary, a second style for the same role). A file's name is in the
// text's colour, semibold under what failed and regular under what
// succeeded, so the report has two weights (both were Medium, the one
// weight 500 in it); a failed one's is on a line of its own, with why under
// it, in plain words in the same colour where that is known, the folder
// it names on a line of its own, secondary, and the system's text under
// that, as it gave it, small and tertiary, 6 px further down (the name ran
// straight into the error, in one ink, after what succeeded; then the error
// was all that said why, and read as a log; then it sat 2 px under the
// folder in its size and ink, and repeated its path as a second
// explanation). It opens as tall as they are, up to a limit.
Components.DialogWindow {
    id: root

    required property var tagEditorApi

    readonly property real contentSpacing: Kirigami.Units.largeSpacing
    readonly property real itemIndent: root.uiPalette.scaledSize(16)
    // The details' scroll bar shows only while they are taller than the
    // window, and their lines leave it room whether it shows or not: lines
    // that wrapped anew, narrower beside it, could need it then, and it
    // stayed (at 24 pt Details opened with the bar, its last line
    // out of view, where the window had been laid out hidden and small).
    readonly property real scrollBarRoom: detailsView.ScrollBar.vertical.width
    readonly property real lineWidth: Math.max(0, detailsView.width - root.scrollBarRoom)
    // The details as shown.
    readonly property string detailsHtml: root.detailsHtmlAt(root.lineWidth)

    // Set as they change, such as where a narrower window breaks a path
    // anew. A new text drops the selection, which goes first: the style
    // warns of a selection the text no longer has.
    onDetailsHtmlChanged: {
        detailsText.deselect()
        detailsText.text = root.detailsHtml
    }

    // TagEditorController.statusDetailSections as rich text: each heading
    // a paragraph, each file's name one of its own and, where it failed,
    // its cause if known and its folder, 2 px apart, and the system's
    // error, 6 px under a cause or 2 px under the name, all indented; 8 px
    // between failed files and 12 px before each section after the first
    // (not a grid unit, 18 px). A path in an error breaks between its
    // folders, those that fit on a line `width` wide whole, and an error's
    // code stays whole (a line broke in "ferrous-tagsave").
    function detailsHtmlAt(width) {
        const sections = root.tagEditorApi.statusDetailSections || []
        const indent = root.itemIndent
        const itemWidth = width - indent
        const fits = function(name) {
            return detailsMetrics.advanceWidth(name) <= itemWidth
        }
        const fitsSmall = function(name) {
            return detailsSmallMetrics.advanceWidth(name) <= itemWidth
        }
        const sectionGap = root.uiPalette.scaledSize(12)
        const fileGap = root.uiPalette.scaledSize(Kirigami.Units.largeSpacing)
        const errorGap = root.uiPalette.scaledSize(2)
        const systemGap = root.uiPalette.scaledSize(6)
        const textColor = root.cssColor(root.uiPalette.text)
        const errorStyle = "font-weight:400; color:" + root.cssColor(root.uiPalette.textSecondary)
        const systemStyle = "font-weight:400; font-size:" + root.uiPalette.smallPointSize + "pt; color:"
            + root.cssColor(root.uiPalette.textTertiary)
        const causeStyle = "font-weight:400; color:" + textColor
        let html = ""
        for (let i = 0; i < sections.length; ++i) {
            const section = sections[i] || {}
            const failed = section.failed === true
            const headingStyle = "font-weight:600; color:"
                + root.cssColor(failed ? root.uiPalette.negative : root.uiPalette.text)
            html += root.paragraph(section.heading, i > 0 ? sectionGap : 0, 0, headingStyle)
            // A file's name, in the text's colour: a failed one's semibold,
            // above why it failed, which is regular (nothing set the name
            // apart from the line under it); a saved one's regular, set
            // apart from its secondary heading by its ink and indent.
            const nameStyle = "font-weight:" + (failed ? "600" : "400") + "; color:" + textColor
            const items = section.items || []
            for (let j = 0; j < items.length; ++j) {
                const file = items[j] || {}
                html += root.paragraph(BreakableText.breakableMessage(String(file.name || "").trim(), fits),
                    failed && j > 0 ? fileGap : 0, indent, nameStyle)
                const cause = String(file.cause || "")
                if (cause.length > 0) {
                    html += root.paragraph(cause, errorGap, indent, causeStyle)
                }
                // The folder a cause is about, on a line of its own under
                // it in the secondary ink, as the quit failure names it
                // ("this folder" named none but in the system's text).
                const folder = String(file.folder || "")
                if (cause.length > 0 && folder.length > 0) {
                    html += root.paragraph(BreakableText.breakablePath(folder, fits), errorGap, indent, errorStyle)
                }
                // The system's own words, for a bug report, set apart from
                // the plain ones above them: small, tertiary, further down.
                const error = String(file.error || "").trim()
                if (error.length > 0) {
                    html += root.paragraph(BreakableText.breakableMessage(error, fitsSmall),
                        cause.length > 0 ? systemGap : errorGap, indent, systemStyle)
                }
            }
        }
        return html
    }

    function paragraph(text, gap, indent, style) {
        return "<p style=\"margin-top:" + gap + "px; margin-bottom:0px; margin-left:" + indent + "px; " + style
            + "\">" + root.escaped(text) + "</p>"
    }

    // Copies the selected details as they read, without the characters
    // that only shape their lines.
    function copySelectedDetails() {
        if (detailsText.selectionStart === detailsText.selectionEnd) {
            return
        }
        detailsClipboardText.text = BreakableText.plainText(
            detailsText.getText(detailsText.selectionStart, detailsText.selectionEnd))
        detailsClipboardText.selectAll()
        detailsClipboardText.copy()
        detailsClipboardText.text = ""
    }

    // A colour as rich text's CSS takes it, opaque.
    function cssColor(color) {
        return Qt.rgba(color.r, color.g, color.b, 1).toString()
    }

    function escaped(value) {
        return String(value || "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    }

    objectName: "tagEditorStatusDetailsDialog"
    title: I18n.i18nc("@title:window", "Tag Change Details")
    minimumWidth: Kirigami.Units.gridUnit * 20
    minimumHeight: Kirigami.Units.gridUnit * 9
    // Its width and its limit below with the default font grow with a
    // larger one, within the screen, but no further than lines of about 70
    // average characters, so a large font keeps a readable measure (at 24 pt
    // the window opened 1556 px wide, its lines near 90 characters long).
    readonly property real readableWidth: Math.ceil(2 * root.contentPadding + root.scrollBarRoom
        + 70 * detailsMetrics.averageCharacterWidth)
    defaultWidth: Math.min(root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 36),
        Math.max(Kirigami.Units.gridUnit * 36, root.readableWidth))
    // As tall as the summary and the details at the width it opens at,
    // each time it opens, up to a limit (it opened 522 px tall
    // for six lines).
    defaultHeight: Math.min(root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 29),
        root.contentPadding
        + (summary.text.length > 0 ? Math.ceil(summarySizer.implicitHeight) + root.contentSpacing : 0)
        + Math.ceil(detailsSizer.implicitHeight) + detailsText.topPadding + detailsText.bottomPadding
        + root.contentPadding + statusDetailsButtons.implicitHeight)
    sizesOnEachOpen: true

    onAboutToShow: statusDetailsCloseButton.forceActiveFocus(Qt.PopupFocusReason)

    footer: Components.DialogButtons {
        id: statusDetailsButtons
        primary: statusDetailsCloseButton
        Button {
            id: statusDetailsCloseButton
            objectName: "tagEditorStatusDetailsCloseButton"
            text: I18n.i18nc("@action:button", "Close")
            icon.name: "window-close"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.reject()
        }
    }

    // The summary and the details at the width the window opens at, which
    // its content has only once it shows: they set its default height.
    Item {
        width: root.openingWidth - 2 * root.contentPadding
        visible: false

        Label {
            id: summarySizer
            width: parent.width
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: summary.text
            font: summary.font
        }

        TextEdit {
            id: detailsSizer
            width: Math.max(0, parent.width - root.scrollBarRoom)
            textFormat: TextEdit.RichText
            wrapMode: TextEdit.Wrap
            text: root.detailsHtmlAt(detailsSizer.width)
            font: detailsText.font
        }

        FontMetrics {
            id: detailsMetrics
            font: detailsText.font
        }

        FontMetrics {
            id: detailsSmallMetrics
            font.family: detailsText.font.family
            font.pointSize: root.uiPalette.smallPointSize
        }

        // Holds the text Copy puts on the clipboard.
        TextEdit {
            id: detailsClipboardText
            textFormat: TextEdit.PlainText
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: root.contentPadding
        anchors.rightMargin: root.contentPadding
        anchors.topMargin: root.contentPadding
        anchors.bottomMargin: root.contentPadding
        spacing: root.contentSpacing

        // The editor's own status, such as "Saved 1 file; 1 failed.".
        Label {
            id: summary
            objectName: "tagEditorStatusDetailsSummary"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: root.tagEditorApi.statusText
            visible: text.length > 0
            font.weight: Font.DemiBold
            color: root.uiPalette.text
        }

        ScrollView {
            id: detailsView
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            TextArea {
                id: detailsText
                objectName: "tagEditorStatusDetailsText"
                readOnly: true
                textFormat: TextEdit.RichText
                wrapMode: TextEdit.Wrap
                Component.onCompleted: detailsText.text = root.detailsHtml
                selectByMouse: true
                // On the summary's x, as plain text on the window; on the
                // right, the scroll bar's room, where the view does not
                // give it to the bar.
                leftPadding: 0
                rightPadding: Math.max(0, root.scrollBarRoom - detailsView.rightPadding)
                topPadding: 0
                bottomPadding: 0
                background: null
                Accessible.name: I18n.i18nc("@label", "Details")

                // Copy, from the keyboard or the context menu, copies the
                // details as they read (see copySelectedDetails).
                function copy() {
                    root.copySelectedDetails()
                }

                Keys.onPressed: event => {
                    if (event.matches(StandardKey.Copy)) {
                        root.copySelectedDetails()
                        event.accepted = true
                    }
                }
            }
        }
    }
}
