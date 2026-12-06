// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Templates 2.15 as T
import org.kde.kirigami 2.20 as Kirigami

// The help text under a control of a form: the base font in the secondary
// colour, which is at least 4.5:1 in both themes. It wraps to the form's
// field column, at most about 63 characters wide: 440 px at the default
// font. In the form's wide
// layout it asks for no more than about 20 characters, so that a long help
// text never turns the form to its narrow layout, with the labels above the
// fields: the labels and the widest field decide that. Under a check box,
// `checkBox`, it starts where that box's text is drawn: a form places its
// rows itself, so the indent is inside. It is 4 px under its control, the
// form's row spacing,
// and leaves 12 px to the next row, or 16 px when it ends a group of rows
// (see FormGroupGap). Disabled, it dims as the form's disabled labels do.
Item {
    id: root

    required property var uiPalette
    // Its text: a paragraph, or sentences set a line each by hand, which
    // run on as one paragraph where the field column is too narrow for
    // their lines (a sentence that wrapped left a word alone on a line).
    property string text
    property alias color: label.color
    property alias font: label.font
    // The check box it explains, if one: of the templates' type, as the
    // style's AbstractButton is a type of its own, which no check box is.
    property T.AbstractButton checkBox: null
    readonly property bool mirrored: root.checkBox !== null && root.checkBox.mirrored
    // How far into the field column the text starts: where the box's text
    // is drawn. The box's content item is no measure of it by itself: it
    // starts at the indicator and holds that one's room as its padding
    // (its x alone left every help 24 px before its option's text).
    property real indent: 0

    // Not a binding of the property's own: the page measures its rows as
    // they are made, and the first read of one would have evaluated it
    // there, which completes the box's style in the middle of the measure
    // and changes what is measured (a binding loop).
    Binding {
        target: root
        property: "indent"
        value: {
            const box = root.checkBox
            if (!box || !box.contentItem) {
                return 0
            }
            return root.mirrored
                ? box.rightPadding + (box.contentItem.rightPadding || 0)
                : box.leftPadding + (box.contentItem.leftPadding || 0)
        }
    }
    // Marks the help texts of a form for the pages that measure its fields.
    readonly property bool formHelpText: true
    // Whether the next row starts another group.
    property bool endsGroup: false
    // The form's space between its rows (Kirigami's, and Configure's),
    // which it puts under this one too.
    readonly property real rowSpacing: Kirigami.Units.smallSpacing
    // The room under the text, besides the row spacing.
    property real trailingSpace: (root.endsGroup
        ? Kirigami.Units.largeSpacing * 2
        : Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing) - root.rowSpacing
    readonly property real maximumTextWidth: Math.round(helpFontMetrics.averageCharacterWidth * 63)
    readonly property real minimumTextWidth: Math.round(helpFontMetrics.averageCharacterWidth * 20)
    // Whether the form it is in has its labels beside the fields. A form
    // keeps its rows as its own children.
    readonly property bool inWideForm: !root.parent || root.parent.wideMode !== false
    // The width of its longest line unwrapped, as set: a paragraph's
    // whole, or the longest of the sentences set a line each. A text lays
    // its lines out up to a pixel wider than their advance.
    readonly property real linesWidth: {
        // For the binding to follow the font: advanceWidth() is a function.
        helpFontMetrics.font
        const lines = root.text.split("\n")
        let widest = 0
        for (let i = 0; i < lines.length; ++i) {
            widest = Math.max(widest, helpFontMetrics.advanceWidth(lines[i]))
        }
        return Math.ceil(widest) + 1
    }
    readonly property real naturalTextWidth: Math.min(root.linesWidth, root.maximumTextWidth)
    // Whether the sentences set a line each keep their lines: where the
    // field column holds the longest whole.
    readonly property bool keepsLines: root.width - root.indent >= root.linesWidth

    implicitWidth: root.indent + (root.inWideForm
        ? Math.min(root.naturalTextWidth, root.minimumTextWidth)
        : root.naturalTextWidth)
    implicitHeight: label.implicitHeight + root.trailingSpace
    Layout.fillWidth: true
    Layout.maximumWidth: root.indent + root.maximumTextWidth
    Accessible.ignored: true

    Label {
        id: label
        objectName: "formHelpTextLabel"
        textFormat: Text.PlainText
        x: root.mirrored ? 0 : root.indent
        width: Math.max(0, root.width - root.indent)
        text: root.keepsLines ? root.text : root.text.replace(/\n/g, " ")
        // Set, so that it follows a mirrored layout, as the box's text does.
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.Wrap
        // Disabled with the control it explains, as dim as the form's
        // disabled labels: the theme's text of its disabled colours (in
        // the secondary colour it read brighter than the disabled rows
        // around it).
        color: root.enabled ? root.uiPalette.textSecondary : Kirigami.Theme.textColor
    }

    FontMetrics {
        id: helpFontMetrics
        font: label.font
    }
}
