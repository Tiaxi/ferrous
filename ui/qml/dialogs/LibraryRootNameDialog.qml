// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components

// Adds a library folder, or renames one, by the name the library shows it
// by. A window of its own, over Configure, whose Library page asks for it,
// or over the main window.
Components.CompactDialogWindow {
    id: root

    required property var uiBridge
    required property string dialogMode
    required property string pathValue
    required property string nameValue
    signal dismissed()

    title: root.dialogMode === "rename"
        ? I18n.i18nc("@title:window", "Rename Library Folder")
        : I18n.i18nc("@title:window", "Add Library Folder")
    // As wide as its form, each time it opens: the folder's path whole, up
    // to a limit, or the name's field, whichever is wider (at 24 pt, a
    // fixed 24 grid units for the path opened it 1232 px wide, 440 px empty
    // beside the name). Measured here, as the form's own implicit width
    // grows no wider than the form is: the window kept the width of the
    // last path it was opened with, and elided a longer one.
    readonly property string folderLabel: I18n.i18nc("@label", "Folder:")
    readonly property string nameLabel: I18n.i18nc("@label:textbox", "Name:")
    contentWidth: Math.ceil(Math.max(labelMetrics.advanceWidth(root.folderLabel),
            labelMetrics.advanceWidth(root.nameLabel)))
        + Kirigami.Units.largeSpacing
        + Math.max(libraryRootPathLabel.Layout.preferredWidth, libraryRootNameField.Layout.maximumWidth)
    defaultWidth: Math.max(root.minimumWidth, root._neededWidth)
    sizesOnEachOpen: true
    initialFocusItem: libraryRootNameField

    onAboutToShow: libraryRootNameField.selectAll()

    onAccepted: {
        const resolvedPath = root.pathValue || ""
        const resolvedName = (libraryRootNameField.text || "").trim()
        if (resolvedPath.length > 0) {
            if (root.dialogMode === "rename") {
                root.uiBridge.setLibraryRootName(resolvedPath, resolvedName)
            } else {
                root.uiBridge.addLibraryRoot(resolvedPath, resolvedName)
            }
        }
        root.dismissed()
    }

    onRejected: root.dismissed()

    footer: Components.DialogButtons {
        id: dialogButtons
        primary: libraryRootNameAcceptButton
        Button {
            id: libraryRootNameAcceptButton
            objectName: "libraryRootNameAcceptButton"
            text: root.dialogMode === "rename"
                ? I18n.i18nc("@action:button", "Rename")
                : I18n.i18nc("@action:button", "Add Folder")
            icon.name: root.dialogMode === "rename" ? "edit-rename" : "folder-add"
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: root.accept()
        }
        Button {
            objectName: "libraryRootNameCancelButton"
            text: I18n.i18nc("@action:button", "Cancel")
            icon.name: "dialog-cancel"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.reject()
        }
    }

    FontMetrics {
        id: labelMetrics
        font: root.uiPalette.baseFont
    }

    Kirigami.FormLayout {
        id: libraryRootNameForm
        objectName: "libraryRootNameForm"
        Layout.fillWidth: true
        // It ends at its help text, the dialogs' inset above the buttons
        // as in a confirmation: Kirigami's form ends in an empty 2 px row,
        // for lining up twin forms, a row spacing under its last (it left
        // 35 px from the help text to the buttons).
        Layout.preferredHeight: implicitHeight - Kirigami.Units.smallSpacing - 2

        // The folder is chosen already: its path to read, not to edit.
        Components.PathLabel {
            id: libraryRootPathLabel
            objectName: "libraryRootPathField"
            Kirigami.FormData.label: root.folderLabel
            Layout.fillWidth: true
            // As wide as the path, up to 24 grid units of the font it is
            // in; a longer one is elided in the middle.
            Layout.preferredWidth: Math.min(Math.ceil(implicitWidth), root.uiPalette.gridUnit * 24)
            path: root.pathValue || ""
        }

        TextField {
            id: libraryRootNameField
            objectName: "libraryRootNameField"
            Kirigami.FormData.label: root.nameLabel
            // As wide as a name, some 30 characters, not the path's 24 grid
            // units: a short label in a field across the dialog (1055 px at
            // 24 pt) put Add Folder far from what was typed. In grid units
            // of the font it is in; a longer name scrolls in it. Kirigami's
            // form makes a text field fill its column, unless it has a
            // maximum width.
            Layout.preferredWidth: root.uiPalette.gridUnit * 14
            Layout.maximumWidth: root.uiPalette.gridUnit * 14
            text: root.nameValue || ""
            selectByMouse: true
            onAccepted: root.accept()
        }

        Components.FormHelpText {
            uiPalette: root.uiPalette
            // It ends the form: the dialog's inset is the room under it.
            trailingSpace: 0
            // Under the name it explains, wrapping at the field's right
            // edge (on one line, it ran past the field, a third right edge
            // beside the field's and the buttons').
            Layout.maximumWidth: libraryRootNameField.Layout.maximumWidth
            text: I18n.i18nc("@info", "Optional. Without a name, the library shows the folder’s path.")
        }
    }
}
