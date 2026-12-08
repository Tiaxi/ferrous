// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

// An item of the app's menus, the menu bar's and the context menus alike,
// whose glyph grows with the font as the menu's words do: 16 px with the
// default 10 pt font, 32 px at 24 pt, and no larger. Every menu item of
// the app is one, or a component made from one, so the size is set here
// alone, through the item's own icon.width and icon.height.
//
// Breeze's item draws its glyph at a small icon's size, 16 px, whatever
// icon.width and icon.height say, beside words that grow with the font.
// Its row is laid out here as Breeze lays it out, with the glyph at the
// item's icon size: the check mark's column, the glyph, the words and the
// shortcut, with the style's spacing between them. The item keeps the
// rest of the style's: its padding and background, its check and radio
// marks, its submenu arrow, and its Alt mnemonics.
//
// In a menu of check marks and glyphs where no item has both, as View's
// and Playback's, the marks and the glyphs share one column, as in
// Breeze's widget menus: as wide as the wider of the two, each centred in
// it, where the glyphs of a menu without marks are. Breeze's item gives
// each a column of its own, which left the marks a glyph's width and two
// spacings from their words. A menu with an item that has both keeps the
// two columns.
MenuItem {
    id: root

    // Whether this item has a glyph of its own.
    readonly property bool hasGlyph: root.icon.name !== "" || root.icon.source.toString() !== ""
    // Whether the menu has check marks, and glyphs: Breeze's menu finds
    // out as its items show.
    readonly property bool menuHasMarks: (root.ListView.view !== null && root.ListView.view.hasCheckables)
        || root.checkable
    readonly property bool menuHasGlyphs: (root.ListView.view !== null && root.ListView.view.hasIcons)
        || root.hasGlyph
    // Whether the marks and the glyphs share the glyphs' column.
    readonly property bool marksShareGlyphColumn: root.menuHasMarks && root.menuHasGlyphs
        && !(root.checkable && root.hasGlyph)
        && !(root.menu !== null && root.menu.hasMarkedGlyphs === true)
    readonly property real markWidth: root.indicator !== null ? root.indicator.width : 0

    // A line under the words that says what the item does, as a combo
    // box's list gives its choices (DialogComboBox), in a quieter colour.
    property string description: ""
    property color descriptionColor: Kirigami.Theme.disabledTextColor
    // The description's size, and its gap under the words.
    property real descriptionPointSize: root.font.pointSize
    property real descriptionSpacing: 0
    // Where the words start in the item's content, for a list that lines
    // them up with its box's: from what the row lays out, not from its
    // layout, which the item's padding sizes.
    readonly property real wordsX: markColumn.Layout.preferredWidth + row.spacing
        + (glyphColumn.visible ? glyphColumn.Layout.preferredWidth + row.spacing + words.Layout.leftMargin : 0)

    // The action's shortcut, as the item shows it: a ShortcutAction's
    // first binding, which the window takes for it, or a plain action's
    // own; undefined for an action without one.
    readonly property var shownShortcut: root.action === null ? undefined
        : root.action.primaryKeyBinding !== undefined ? root.action.primaryKeyBinding
        : root.action.shortcut

    // A glyph beside a line of the menu's text: the largest icon size a
    // line of the font holds, at most a medium icon's 32 px.
    readonly property int glyphSize: Math.min(Kirigami.Units.iconSizes.medium,
                                              Kirigami.Units.iconSizes.sizeForLabels)
    icon.width: root.glyphSize
    icon.height: root.glyphSize
    // The gap between the glyphs' column and the words, which grows with
    // the words: the row's spacing up to 22 px glyphs (about 12 pt), and
    // a quarter of a line of the menu's font above, 11 px at 24 pt. At the
    // row's spacing a large glyph crowded its words, and at a quarter of
    // the glyph, which stops growing at 32 px, it still read pinched there.
    readonly property real glyphGap: Math.max(row.spacing, Math.round(lineMetrics.height / 4))
    // The least gap between the words and the shortcut, or a context
    // menu's key, on a menu's widest row: two lines of the menu's font,
    // about 38 px at 10 pt and 88 px at 24 pt, so it reads at every size as
    // it does at the default font. The style's item is as wide as its
    // content and a submenu arrow's slot, which every item keeps and whose
    // room goes to the words, so the gap was the row's spacing and that
    // slot, 37 px at every font: clear at 10 pt, tight beside 24 pt words
    // ("Seek Backward Shift+Left").
    readonly property real shortcutGap: 2 * Math.round(lineMetrics.height)
    // What the shortcut adds before it to reach that gap: the row's
    // spacing and the arrow's slot are there already.
    readonly property real shortcutMargin: Math.max(0, root.shortcutGap - row.spacing
        - (root.arrow !== null ? root.arrow.implicitWidth : 0))

    // A line of the menu's font, which its items' words are set in: a
    // heading's smaller words keep the other items' gaps, so its words
    // line up with theirs.
    FontMetrics {
        id: lineMetrics
        font: root.menu !== null ? root.menu.font : root.font
    }

    // `mnemonicLabel`, the words with "&" before the mnemonic and "&&" for
    // an ampersand, as styled text: every character escaped, and the
    // mnemonic underlined when `underlined`. Kirigami's rich text label
    // leaves the words' markup as markup.
    function styledLabel(mnemonicLabel, underlined) {
        const escaped = function(character) {
            switch (character) {
            case "&": return "&amp;"
            case "<": return "&lt;"
            case ">": return "&gt;"
            case "\"": return "&quot;"
            default: return character
            }
        }
        const text = String(mnemonicLabel || "")
        let styled = ""
        for (let i = 0; i < text.length; ++i) {
            const character = text[i]
            if (character === "&" && i + 1 < text.length) {
                const next = text[++i]
                styled += next !== "&" && underlined
                    ? "<u>" + escaped(next) + "</u>"
                    : escaped(next)
            } else {
                styled += escaped(character)
            }
        }
        return styled
    }

    contentItem: RowLayout {
        id: row
        objectName: "appMenuItemRow"
        // A mirrored item, where Breeze draws its mark on the right, reads
        // from the right: the mark's column, the glyph, the words aligned
        // right, and the shortcut.
        LayoutMirroring.enabled: root.mirrored
        LayoutMirroring.childrenInherit: true

        // The check mark's own column, in every item of a menu that has
        // marks that do not share the glyphs' column.
        Item {
            id: markColumn
            Layout.preferredWidth: root.menuHasMarks && !root.marksShareGlyphColumn
                ? root.markWidth
                : Kirigami.Units.smallSpacing
        }
        // The glyph's column, in every item of a menu that has glyphs, and
        // the mark's too where they share it.
        Item {
            id: glyphColumn
            objectName: "appMenuItemGlyphColumn"
            Layout.alignment: Qt.AlignVCenter
            Layout.preferredWidth: root.marksShareGlyphColumn
                ? Math.max(root.markWidth, root.icon.width)
                : root.icon.width
            Layout.preferredHeight: root.icon.height
            visible: root.menuHasGlyphs

            Kirigami.Icon {
                objectName: "appMenuItemIcon"
                anchors.centerIn: parent
                width: root.icon.width
                height: root.icon.height
                source: root.icon.name !== "" ? root.icon.name : root.icon.source
                color: root.icon.color
                selected: root.pressed
            }
        }
        // The words, and the description under them, if any.
        ColumnLayout {
            id: words
            Layout.alignment: Qt.AlignVCenter
            Layout.fillWidth: true
            Layout.leftMargin: glyphColumn.visible ? root.glyphGap - row.spacing : 0
            spacing: root.descriptionSpacing
            visible: root.text.length > 0 || root.description.length > 0

            Label {
                id: label
                objectName: "appMenuItemLabel"
                Layout.fillWidth: true
                // The words, with the mnemonic underlined while Alt is held,
                // as Breeze shows them; the words' own markup shows as text.
                textFormat: Text.StyledText
                text: root.styledLabel(root.Kirigami.MnemonicData.mnemonicLabel,
                                       root.Kirigami.MnemonicData.active)
                font: root.font
                color: root.pressed ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                elide: Text.ElideRight
                visible: root.text.length > 0
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
            }
            Label {
                objectName: "appMenuItemDescription"
                Layout.fillWidth: true
                visible: root.description.length > 0
                textFormat: Text.PlainText
                text: root.description
                font.family: root.font.family
                font.pointSize: root.descriptionPointSize
                color: root.pressed ? Kirigami.Theme.highlightedTextColor : root.descriptionColor
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
            }
        }
        // The action's shortcut, in the platform's words.
        Label {
            objectName: "appMenuItemShortcut"
            Layout.alignment: Qt.AlignVCenter
            Layout.leftMargin: root.shortcutMargin
            // Only with a shortcut to show: an action without one, such as
            // a ShortcutAction with no binding, keeps no room for it.
            visible: text.length > 0
            textFormat: Text.PlainText
            text: root.shownShortcut !== undefined ? itemShortcut.nativeText : ""
            font: root.font
            color: label.color
            horizontalAlignment: Text.AlignRight
            verticalAlignment: Text.AlignVCenter

            Shortcut {
                id: itemShortcut
                sequence: root.shownShortcut !== undefined ? root.shownShortcut : ""
                enabled: false
            }
        }
        Item {
            Layout.preferredWidth: Kirigami.Units.smallSpacing
        }
    }

    // While its menu is open, the item takes the shortcut it shows, its
    // ShortcutAction's first binding, as Qt's items take their action's:
    // the open menu keeps the key from the main window's shortcuts
    // (WindowShortcuts), so it still has one owner. The other bindings
    // wait for the menu to close, so they never take a mnemonic's key. A
    // plain action's shortcut is Qt's to take.
    Shortcut {
        sequence: root.action !== null && root.action.primaryKeyBinding !== undefined
            ? root.action.primaryKeyBinding : ""
        context: Qt.WindowShortcut
        enabled: root.visible && root.action !== null && root.action.enabled
        onActivated: root.action.trigger(root)
    }

    // The style's mark, centred in the column it shares with the glyphs.
    Binding {
        target: root.indicator
        property: "x"
        when: root.marksShareGlyphColumn && root.indicator !== null
        value: root.contentItem.x + glyphColumn.x + (glyphColumn.width - root.markWidth) / 2
    }
}
