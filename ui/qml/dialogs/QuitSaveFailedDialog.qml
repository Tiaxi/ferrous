// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import FerrousUi 1.0
import "../components" as Components

// Shown when the settings, the queue, or Last.fm's scrobbles could not be
// saved before quitting.
Components.CompactDialogWindow {
    id: root

    // What could not be saved and why, as BridgeClient's
    // quitSaveFailureMap gives it: "settings", "queue" and "scrobbles";
    // "reasons", each a "cause", a code put in words here, and the
    // "folder" it concerns; and "detail", the system's text. A failure
    // Ferrous tells of itself has a "cause" of its own instead: the
    // window's own timeout gives "notAnswered", a stopped engine
    // "engineStopped".
    property var failure: ({})

    // Each of these names only what failed, with "and": all of it failed
    // ("its settings or the queue" could be read as one of the two).
    readonly property string leadText: {
        const failure = root.failure || {}
        if (failure.cause === "notAnswered") {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t confirm that its settings and the queue were saved.")
        }
        const settings = failure.settings === true
        const queue = failure.queue === true
        const scrobbles = failure.scrobbles === true
        if (settings && queue && scrobbles) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save its settings, queue and unsent Last.fm scrobbles.")
        }
        if (settings && queue) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save its settings and queue.")
        }
        if (settings && scrobbles) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save its settings and unsent Last.fm scrobbles.")
        }
        if (queue && scrobbles) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save the queue and unsent Last.fm scrobbles.")
        }
        if (settings) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save its settings.")
        }
        if (queue) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save the queue.")
        }
        if (scrobbles) {
            return I18n.i18nc("@info", "Ferrous couldn\u2019t save unsent Last.fm scrobbles.")
        }
        return I18n.i18nc("@info", "Some recent changes weren\u2019t saved.")
    }

    // Why, where Ferrous tells it of itself, with no folder to blame: the
    // window's timeout or a stopped engine. Empty otherwise.
    readonly property string causeText: {
        switch (String((root.failure || {}).cause || "")) {
        case "engineStopped":
            return I18n.i18nc("@info why the settings and the queue could not be saved",
                "The playback engine has stopped.")
        case "notAnswered":
            return I18n.i18nc("@info why the settings and the queue may not have been saved",
                "Saving didn\u2019t finish in time.")
        default:
            return ""
        }
    }

    // Why the backend's saves failed, once for each folder and cause, each
    // in plain words and with its folder, which is what the user has to
    // fix: { text, folder }, the folder empty when none is to blame (the
    // system's two near-identical texts, one a file, said it before).
    readonly property var shownReasons: {
        const reasons = (root.failure || {}).reasons || []
        const shown = []
        for (let i = 0; i < reasons.length; ++i) {
            const reason = reasons[i] || {}
            const folder = String(reason.folder || "")
            const text = root.reasonText(String(reason.cause || ""), folder.length > 0)
            if (text.length > 0) {
                shown.push({ text: text, folder: folder })
            }
        }
        return shown
    }

    // A cause in plain words, as a lead-in to its folder where it has one;
    // empty for a cause with nothing to say. A cause it can't name says
    // that the system's text has it, under Details.
    function reasonText(cause, hasFolder) {
        switch (cause) {
        case "permission":
            return hasFolder
                ? I18n.i18nc("@info why files could not be saved, before the folder's path",
                    "You don\u2019t have permission to write in this folder:")
                : I18n.i18nc("@info why Ferrous's settings, queue or scrobbles could not be saved",
                    "You don\u2019t have permission to write in Ferrous\u2019s settings folder.")
        case "readOnlyFileSystem":
            return hasFolder
                ? I18n.i18nc("@info why files could not be saved, before the folder's path",
                    "This folder is on a read-only file system:")
                : I18n.i18nc("@info why Ferrous's settings, queue or scrobbles could not be saved",
                    "Ferrous\u2019s settings folder is on a read-only file system.")
        case "noSpace":
            return hasFolder
                ? I18n.i18nc("@info why files could not be saved, before the folder's path",
                    "The disk that holds this folder is full:")
                : I18n.i18nc("@info why a file could not be saved", "There isn\u2019t enough free space on the disk.")
        case "notLoaded":
            return I18n.i18nc("@info why a save would overwrite unread data, before the folder path",
                "Ferrous kept the files it couldn\u2019t load at startup. Fix the problem shown in Details "
                + "and restart Ferrous, or move those files aside and retry saving in this folder:")
        case "busy":
            return I18n.i18nc("@info why Last.fm scrobbles could not be saved before quitting",
                "Last.fm is busy, possibly waiting for the network, and didn\u2019t save its unsent scrobbles "
                + "in time.")
        default:
            if (hasFolder) {
                return I18n.i18nc("@info why files could not be saved, for a cause the system's message under "
                    + "Details gives, before the folder's path",
                    "The system reported an error while saving in this folder:")
            }
            return root.detailLines.length > 0
                ? I18n.i18nc("@info why files could not be saved, for a cause the system's message under "
                    + "Details gives", "The system reported an error while saving.")
                : ""
        }
    }

    // What Quit Anyway loses, named from the same flags as the lead (one
    // fixed sentence named scrobbles under a lead that said only the
    // settings had failed). Where Ferrous can't tell whether they were
    // saved, it says they may be lost.
    readonly property string consequenceText: {
        const failure = root.failure || {}
        if (failure.cause === "notAnswered" || failure.cause === "engineStopped") {
            return I18n.i18nc("@info", "Quit Anyway may lose unsaved settings and queue changes.")
        }
        const settings = failure.settings === true
        const queue = failure.queue === true
        const scrobbles = failure.scrobbles === true
        if (settings && queue && scrobbles) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved settings, queue changes and unsent Last.fm scrobbles.")
        }
        if (settings && queue) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved settings and queue changes.")
        }
        if (settings && scrobbles) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved settings and unsent Last.fm scrobbles.")
        }
        if (queue && scrobbles) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved queue changes and unsent Last.fm scrobbles.")
        }
        if (settings) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved settings.")
        }
        if (queue) {
            return I18n.i18nc("@info", "Quit Anyway loses unsaved queue changes.")
        }
        if (scrobbles) {
            return I18n.i18nc("@info", "Quit Anyway loses unsent Last.fm scrobbles.")
        }
        return I18n.i18nc("@info", "Quit Anyway loses the changes that weren\u2019t saved.")
    }
    readonly property string detailText: String((root.failure || {}).detail || "")
    // The system's errors, one a line as the backend joins them.
    readonly property var detailLines: root.detailText.split("\n")
        .map(line => line.trim()).filter(line => line.length > 0)
    // Whether the system's errors show, under Details: closed each time
    // the dialog opens, as KDE's detailed errors are.
    property bool detailsShown: false

    signal retryRequested()
    signal quitRequested()

    objectName: "quitSaveFailedDialog"
    title: I18n.i18nc("@title:window", "Couldn\u2019t Save Before Quitting")
    onVisibleChanged: {
        if (!root.visible) {
            root.detailsShown = false
        }
    }
    // Escape and the title bar's close button keep Ferrous open.
    // At least as wide as the heading, which is one line in any font.
    contentWidth: quitSaveFailedHeading.implicitWidth

    footer: Components.DialogFooter {
        id: dialogButtons
        primary: quitSaveFailedRetryButton
        Button {
            id: quitSaveFailedRetryButton
            objectName: "quitSaveFailedRetryButton"
            text: I18n.i18nc("@action:button", "Retry")
            icon.name: "view-refresh"
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: {
                // Hidden at once: a second click finds no button.
                root.dismiss()
                root.retryRequested()
            }
        }
        Button {
            objectName: "quitSaveFailedQuitButton"
            text: I18n.i18nc("@action:button", "Quit Anyway")
            icon.name: "application-exit"
            DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
            onClicked: {
                root.dismiss()
                root.quitRequested()
            }
        }
    }

    // What wasn't saved, semibold, then why, once for each folder and
    // cause, each in plain words over its folder, in the secondary ink,
    // as a confirmation's path and explanation are (the system's two
    // near-identical texts filled the dialog, between the cause and what
    // quitting loses; then three inks). The reasons are the lead's body,
    // the dialog's spacing below it as under every confirmation's lead
    // (2 px under it, the first reason read as its subtitle); a reason
    // keeps its folder close, as a question keeps its path.
    Label {
        id: quitSaveFailedHeading
        objectName: "quitSaveFailedHeading"
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        // The lead, semibold, as every dialog's first sentence is. It
        // names what wasn't saved ("Some recent changes weren't saved."
        // left that to the system's text under it).
        font.weight: Font.DemiBold
        textFormat: Text.PlainText
        text: root.leadText
    }

    ColumnLayout {
        objectName: "quitSaveFailedReasons"
        Layout.fillWidth: true
        visible: root.causeText.length > 0 || root.shownReasons.length > 0
        spacing: 2

        Label {
            objectName: "quitSaveFailedCause"
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.WordWrap
            color: root.uiPalette.textSecondary
            textFormat: Text.PlainText
            text: root.causeText
        }

        Repeater {
            model: root.shownReasons

            ColumnLayout {
                id: reason
                required property var modelData
                required property int index
                objectName: "quitSaveFailedReason"
                Layout.fillWidth: true
                // Each reason apart from the one before.
                Layout.topMargin: reason.index > 0 ? root.uiPalette.scaledSize(6) : 0
                spacing: 2

                Label {
                    objectName: "quitSaveFailedReasonText"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: root.uiPalette.textSecondary
                    textFormat: Text.PlainText
                    text: reason.modelData.text
                }

                Components.PathLabel {
                    objectName: "quitSaveFailedReasonFolder"
                    Layout.fillWidth: true
                    visible: path.length > 0
                    color: root.uiPalette.textSecondary
                    path: reason.modelData.folder
                }
            }
        }
    }

    Label {
        objectName: "quitSaveFailedConsequence"
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: root.uiPalette.textSecondary
        // What quitting now loses, by its name, rather than "them", which
        // could be read as the error above it (a sentence on unsaved
        // changes first said "not saved" a third time). Retry says what it
        // does itself ("Retry saves again." repeated it). It suggests no
        // cure: the reasons above say why, which is not always a full disk.
        textFormat: Text.PlainText
        text: root.consequenceText
    }

    // The system's errors, such as "failed to replace …: Permission denied
    // (os error 13)", behind Details, as KDE's detailed errors keep them:
    // closed as the dialog opens, and selectable, for a bug report. Each is
    // a paragraph of its own in the small font and the secondary ink, 6 px
    // apart (they ran together as one grey block, and one error's wrapped
    // line began on the next's edge). A path in one breaks between its
    // folders, and the error's code stays whole ("13)" was alone on a
    // line). The window grows to hold them.
    ColumnLayout {
        objectName: "quitSaveFailedDetailsSection"
        Layout.fillWidth: true
        visible: root.detailLines.length > 0
        spacing: root.uiPalette.scaledSize(4)

        Components.TextToolButton {
            id: detailsButton
            objectName: "quitSaveFailedDetailsButton"
            // Its glyph on the text's edge, as the disclosure of KDE's
            // detailed errors is; the frame of hover and focus around it.
            Layout.leftMargin: -detailsButton.leftPadding
            // Closed, in the secondary ink, under the consequence it
            // follows; in the text's when it is wanted: under the pointer,
            // pressed, with keyboard focus or open.
            readonly property bool quiet: !root.detailsShown && !detailsButton.hovered
                && !detailsButton.down && !detailsButton.visualFocus
            textColor: detailsButton.quiet ? root.uiPalette.textSecondary : root.uiPalette.text
            icon.color: detailsButton.quiet ? root.uiPalette.textSecondary : "transparent"
            text: I18n.i18nc("@action:button show or hide the system's error messages", "Details")
            icon.name: root.detailsShown
                ? "arrow-down"
                : (detailsButton.mirrored ? "arrow-left" : "arrow-right")
            Accessible.name: detailsButton.text
            onClicked: root.detailsShown = !root.detailsShown
            // Enter opens or closes them, as Space does, rather than
            // pressing Retry, the dialog's default button.
            Keys.onReturnPressed: root.detailsShown = !root.detailsShown
            Keys.onEnterPressed: root.detailsShown = !root.detailsShown
        }

        ColumnLayout {
            objectName: "quitSaveFailedMessage"
            // The errors as the backend gave them.
            readonly property string message: root.detailText
            Layout.fillWidth: true
            visible: root.detailsShown
            spacing: root.uiPalette.scaledSize(6)

            Repeater {
                model: root.detailLines

                Components.SelectableMessage {
                    required property string modelData
                    objectName: "quitSaveFailedMessageLine"
                    Layout.fillWidth: true
                    font.pointSize: root.uiPalette.smallPointSize
                    color: root.uiPalette.textSecondary
                    message: modelData
                }
            }
        }
    }
}
