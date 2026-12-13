// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences
import "../dialogs" as Dialogs

// The library folders, which change at once, and the library's settings,
// which change on OK or Apply.
Preferences.PreferencesPage {
    id: root

    required property var uiBridge
    required property var windowRoot
    required property var promptAddLibraryRoot
    required property var openLibraryRootNameDialog

    readonly property var rootEntries: root.uiBridge.libraryRootEntries || []
    // The folder the buttons act on: the one the user selects, none at
    // first, so the list shows no selection until there is one.
    property int currentRootIndex: -1
    readonly property var currentRoot: root.currentRootIndex >= 0
        && root.currentRootIndex < root.rootEntries.length
        ? root.rootEntries[root.currentRootIndex]
        : null
    // The folders' menu, once it has opened.
    property var _rootContextMenu: null

    // The rows' name column: as wide as the widest folder name, up to 8
    // grid units scaled with the font, past which a name elides, so every
    // path starts at one x (each began where its own name ended). A row
    // without a name leaves the column empty; with no names, there is no
    // column.
    readonly property real rootNameColumnWidth: {
        let widest = 0
        for (let i = 0; i < rootNameMeasures.count; ++i) {
            const measure = rootNameMeasures.itemAt(i)
            if (measure) {
                widest = Math.max(widest, measure.implicitWidth)
            }
        }
        return Math.min(widest, root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 8))
    }

    // The rows' inset, and the gap between their parts.
    readonly property real rootRowInset: Kirigami.Units.largeSpacing + 2
    // The widest folder's line whole: its icon, name, path and track count,
    // as the rows draw them, and the list's frame.
    readonly property real rootLineWidth: {
        // The binding follows the fonts: advanceWidth() is a function,
        // which it cannot follow.
        rootPathMetrics.font
        rootCountMetrics.font
        if (root.rootEntries.length === 0) {
            return 0
        }
        let pathAndCount = 0
        for (let i = 0; i < root.rootEntries.length; ++i) {
            const entry = root.rootEntries[i] || {}
            pathAndCount = Math.max(pathAndCount, Math.ceil(rootPathMetrics.advanceWidth(entry.path || ""))
                + Math.ceil(rootCountMetrics.advanceWidth(root.trackCountText(entry.trackCount || 0))))
        }
        const name = root.rootNameColumnWidth > 0
            ? Math.ceil(root.rootNameColumnWidth) + root.uiPalette.scaledSize(root.rootRowInset) : 0
        return 2 * rootListFrame.frameWidth + 4 * root.rootRowInset + root.uiPalette.labelIconSize
            + name + pathAndCount
    }
    // The labels go above the fields where that line doesn't fit beside
    // them, with the list's width for it (at 24 pt in a narrow window, the
    // paths read "/srv/…lbums"). Up to 27 grid units, scaled with the font:
    // Configure opens wide enough for that on a screen with room, where a
    // longer path elides, and the labels stay.
    fieldsReadingWidth: Math.min(root.rootLineWidth, root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 27))

    function trackCountText(count) {
        return I18n.i18ncp("@info", "%1 track", "%1 tracks", count)
    }

    function rootDisplayName(entry) {
        return entry ? (entry.displayName || entry.path || "") : ""
    }

    // Removing a folder takes its tracks out of the library, so it asks
    // first.
    function requestRemoveRoot(path, displayName, trackCount) {
        removeRootConfirmDialog.rootPath = path
        // The path on a line of its own, elided in the middle.
        removeRootConfirmDialog.message = displayName === path
            ? I18n.i18nc("@info", "Remove this library folder?")
            : I18n.i18nc("@info folder name", "Remove the library folder “%1”?", displayName)
        removeRootConfirmDialog.path = path
        removeRootConfirmDialog.details = I18n.i18ncp("@info",
            "This removes its %1 track from the library. "
                + "The files themselves stay on disk, and adding the folder again brings them back.",
            "This removes its %1 tracks from the library. "
                + "The files themselves stay on disk, and adding the folder again brings them back.",
            trackCount)
        removeRootConfirmDialog.open()
    }

    function removeCurrentRoot() {
        const entry = root.currentRoot
        if (entry) {
            root.requestRemoveRoot(entry.path || "", root.rootDisplayName(entry), entry.trackCount || 0)
        }
    }

    function renameCurrentRoot() {
        const entry = root.currentRoot
        if (entry) {
            root.openLibraryRootNameDialog("rename", entry.path || "", entry.name || "")
        }
    }

    function rescanCurrentRoot() {
        const entry = root.currentRoot
        if (entry) {
            root.uiBridge.rescanLibraryRoot(entry.path || "")
        }
    }

    function openCurrentRoot() {
        const entry = root.currentRoot
        if (entry) {
            root.uiBridge.openInFileBrowser(entry.path || "")
        }
    }

    // Opens the folders' menu at a point of `item`. The menu is made the
    // first time it opens, not with the page: Configure makes every page
    // before its first frame (#734). (Not in a Loader: an item here is a
    // row of the form.)
    function popupRootMenuAt(item, x, y) {
        if (!root._rootContextMenu) {
            root._rootContextMenu = rootContextMenuComponent.createObject(root)
        }
        root._rootContextMenu.popupAt(item, x, y)
    }

    onRootEntriesChanged: {
        if (root.currentRootIndex >= root.rootEntries.length) {
            root.currentRootIndex = root.rootEntries.length - 1
        }
    }

    title: I18n.i18nc("@title preferences page", "Library")

    // The folders take the column's width up to 29 grid units, scaled with
    // the font (at 24 pt the list stopped at its buttons' width
    // and cut the path beside free room), and no less than their buttons
    // need: a long path elides.
    ColumnLayout {
        Kirigami.FormData.label: I18n.i18nc("@label", "Library folders:")
        // On the first folder's line: the form centres its label on the
        // line's height, at its top (at the list's top, the label
        // was 5 px above the folder's name).
        Kirigami.FormData.buddyFor: firstRootLine
        Layout.fillWidth: true
        Layout.minimumWidth: rootButtons.implicitWidth
        Layout.preferredWidth: Math.max(root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 16), rootButtons.implicitWidth)
        Layout.maximumWidth: Math.max(root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 29), rootButtons.implicitWidth)
        spacing: Kirigami.Units.largeSpacing

        // A framed list, as the app's other lists: the view colour in a
        // 1 px seam, its rows edge to edge inside it. Three rows tall at
        // least, so a single folder sits in a visible list rather than
        // reading as a text field, and up to eight before it scrolls.
        Rectangle {
            id: rootListFrame
            objectName: "libraryRootListFrame"
            readonly property int frameWidth: 1
            Layout.fillWidth: true
            // From the folders, not whether the list shows: a page out of
            // view shows nothing, and keeps its height for Configure's.
            implicitHeight: Math.max(root.uiPalette.rowHeight * 3, root.rootEntries.length > 0
                ? Math.min(rootList.contentHeight, root.uiPalette.rowHeight * 8)
                : emptyRootsLabel.implicitHeight + 2 * Kirigami.Units.largeSpacing) + 2 * frameWidth
            color: root.uiPalette.view
            border.width: frameWidth
            border.color: root.uiPalette.seam

            // Where the first folder's line is, inside the frame, a row tall:
            // the form's label sits beside it, on its folder's baseline.
            Item {
                id: firstRootLine
                objectName: "libraryFirstRootLine"
                y: rootListFrame.frameWidth
                width: parent.width
                height: root.uiPalette.rowHeight
            }

            FontMetrics {
                id: rootPathMetrics
                font: root.uiPalette.baseFont
            }

            FontMetrics {
                id: rootCountMetrics
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.smallPointSize
                font.features: root.uiPalette.tabularFigures
            }

            // Measures the folder names as the rows draw them.
            Repeater {
                id: rootNameMeasures
                model: root.rootEntries

                Label {
                    required property var modelData
                    visible: false
                    textFormat: Text.PlainText
                    text: (modelData && modelData.name) || ""
                }
            }

            Label {
                id: emptyRootsLabel
                objectName: "libraryRootsEmptyLabel"
                anchors.centerIn: parent
                width: parent.width - 2 * Kirigami.Units.largeSpacing
                visible: root.rootEntries.length === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: root.uiPalette.textSecondary
                textFormat: Text.PlainText
                text: I18n.i18nc("@info", "No library folders yet.")
            }

            ListView {
                id: rootList
                objectName: "libraryRootList"
                anchors.fill: parent
                anchors.margins: rootListFrame.frameWidth
                visible: root.rootEntries.length > 0
                clip: true
                model: root.rootEntries
                currentIndex: root.currentRootIndex
                activeFocusOnTab: true
                keyNavigationEnabled: true
                boundsBehavior: Flickable.StopAtBounds
                pixelAligned: true
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                Accessible.role: Accessible.List
                Accessible.name: I18n.i18nc("@label", "Library folders")
                onCurrentIndexChanged: root.currentRootIndex = currentIndex
                // The keyboard arriving with no folder selected selects
                // the first, where its ring then shows; a click selects
                // the folder it is on.
                onActiveFocusChanged: {
                    if (activeFocus && InputModality.keyboard && currentIndex < 0 && count > 0) {
                        currentIndex = 0
                    }
                }

                Keys.onReturnPressed: root.openCurrentRoot()
                Keys.onEnterPressed: root.openCurrentRoot()
                Keys.onDeletePressed: root.removeCurrentRoot()
                Keys.onPressed: function(event) {
                    if (event.key !== Qt.Key_Menu
                            && !(event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
                        return
                    }
                    event.accepted = true
                    if (rootList.currentIndex < 0) {
                        return
                    }
                    // Under the selected folder, scrolled into view: the
                    // menu opens beside the row (see AppMenu.popupAt). A
                    // row taller than the list shows from its top, so the
                    // menu opens at the list's bottom edge, on the row.
                    rootList.positionViewAtIndex(rootList.currentIndex, ListView.Contain)
                    const row = rootList.currentItem
                    if (row) {
                        const listBottom = row.mapFromItem(rootList, 0, rootList.height).y
                        root.popupRootMenuAt(row, 0, Math.min(row.height, listBottom))
                    }
                }

                delegate: ItemDelegate {
                    id: rootRow
                    objectName: "libraryRootRow"
                    required property int index
                    required property var modelData
                    readonly property var rootEntry: modelData || ({})
                    readonly property string rootPath: rootEntry.path || ""
                    readonly property string rootName: rootEntry.name || ""
                    readonly property string unwatchedReason: rootEntry.unwatchedReason || ""
                    readonly property string scanProblem: rootEntry.scanProblem || ""
                    readonly property int trackCount: rootEntry.trackCount || 0

                    width: ListView.view.width
                    // A list row, and a note under it, with a small
                    // spacing under the note.
                    readonly property bool hasNotes: rootRow.unwatchedReason.length > 0
                        || rootRow.scanProblem.length > 0
                    implicitHeight: rowColumn.implicitHeight + rootRow.bottomPadding
                    padding: 0
                    // Set here: the style gives every row but a list's last
                    // a bottom padding of its own, which `padding` does not
                    // reset, so each folder's line was 2 px above the last
                    // one's.
                    topPadding: 0
                    bottomPadding: rootRow.hasNotes ? Kirigami.Units.smallSpacing : 0
                    highlighted: ListView.isCurrentItem
                    focusPolicy: Qt.NoFocus
                    Accessible.role: Accessible.ListItem
                    Accessible.name: rootRow.rootName.length > 0
                        ? I18n.i18nc("@info folder name, path, track count", "%1, %2, %3",
                            rootRow.rootName, rootRow.rootPath, root.trackCountText(rootRow.trackCount))
                        : I18n.i18nc("@info path, track count", "%1, %2", rootRow.rootPath,
                            root.trackCountText(rootRow.trackCount))

                    onClicked: {
                        rootList.currentIndex = rootRow.index
                        rootList.forceActiveFocus(Qt.MouseFocusReason)
                    }
                    onDoubleClicked: {
                        rootList.currentIndex = rootRow.index
                        root.openCurrentRoot()
                    }
                    onPressAndHold: {
                        rootList.currentIndex = rootRow.index
                        root.popupRootMenuAt(rootRow, rootRow.pressX, rootRow.pressY)
                    }

                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: function(eventPoint) {
                            rootList.currentIndex = rootRow.index
                            root.popupRootMenuAt(rootRow, eventPoint.position.x, eventPoint.position.y)
                        }
                    }

                    background: Components.RowBackground {
                        uiPalette: root.uiPalette
                        scrollbarLane: 0
                        hovered: rootRow.hovered
                        selected: rootRow.highlighted
                        active: rootList.activeFocus
                        // The ring only while the keyboard is in use, as
                        // in the app's other lists.
                        focused: rootRow.highlighted && rootList.activeFocus && InputModality.keyboard
                    }

                    contentItem: ColumnLayout {
                        id: rowColumn
                        spacing: 0

                        // The folder's line, a list row's height.
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredHeight: root.uiPalette.rowHeight
                            Layout.leftMargin: root.rootRowInset
                            Layout.rightMargin: root.rootRowInset
                            spacing: root.rootRowInset

                            Kirigami.Icon {
                                objectName: "libraryRootIcon"
                                implicitWidth: root.uiPalette.labelIconSize
                                implicitHeight: root.uiPalette.labelIconSize
                                // The symbolic glyph, which Breeze has in one
                                // colour at every size: its 32 px "folder" is
                                // in full colour, which the mask left blue.
                                source: "folder-symbolic"
                                color: root.uiPalette.textSecondary
                                isMask: true
                                Accessible.ignored: true
                            }

                            Label {
                                objectName: "libraryRootName"
                                visible: root.rootNameColumnWidth > 0
                                Layout.preferredWidth: root.rootNameColumnWidth
                                // The gap to the path: the row's 10 px with
                                // the default font, and larger with a larger
                                // one, so the two columns stay apart (at
                                // 24 pt, 10 px between names and paths was
                                // too little).
                                Layout.rightMargin: root.uiPalette.scaledSize(parent.spacing) - parent.spacing
                                textFormat: Text.PlainText
                                text: rootRow.rootName
                                color: root.uiPalette.text
                                elide: Text.ElideRight
                                Accessible.ignored: true
                            }

                            Components.PathLabel {
                                objectName: "libraryRootPath"
                                Layout.fillWidth: true
                                path: rootRow.rootPath
                                color: rootRow.rootName.length > 0 ? root.uiPalette.textSecondary : root.uiPalette.text
                                Accessible.ignored: true
                            }

                            Label {
                                objectName: "libraryRootTrackCount"
                                textFormat: Text.PlainText
                                text: root.trackCountText(rootRow.trackCount)
                                font.pointSize: root.uiPalette.smallPointSize
                                font.features: root.uiPalette.tabularFigures
                                color: root.uiPalette.textTertiaryOn(rootRow.highlighted, rootRow.hovered)
                                Accessible.ignored: true
                            }
                        }

                        // A path or a system error in the reasons wraps
                        // as a message's does.
                        Components.MessageLabel {
                            objectName: "libraryRootUnwatchedLabel"
                            Layout.fillWidth: true
                            Layout.leftMargin: 2 * Kirigami.Units.largeSpacing + 4 + root.uiPalette.labelIconSize
                            Layout.rightMargin: Kirigami.Units.largeSpacing + 2
                            visible: rootRow.unwatchedReason.length > 0
                            message: I18n.i18nc("@info:status", "Not watched for changes: %1", rootRow.unwatchedReason)
                            font.pointSize: root.uiPalette.smallPointSize
                            color: root.uiPalette.textSecondary
                        }

                        // Stays until a rescan of the whole folder finds nothing wrong.
                        Components.MessageLabel {
                            objectName: "libraryRootScanProblemLabel"
                            Layout.fillWidth: true
                            Layout.leftMargin: 2 * Kirigami.Units.largeSpacing + 4 + root.uiPalette.labelIconSize
                            Layout.rightMargin: Kirigami.Units.largeSpacing + 2
                            visible: rootRow.scanProblem.length > 0
                            message: I18n.i18nc("@info:status problem the last library scan found", "Last scan: %1", rootRow.scanProblem)
                            font.pointSize: root.uiPalette.smallPointSize
                            color: root.uiPalette.negative
                            Accessible.role: Accessible.AlertMessage
                            Accessible.name: I18n.i18nc("@info folder name, problem",
                                "Problem with library folder %1: %2",
                                root.rootDisplayName(rootRow.rootEntry), rootRow.scanProblem)
                        }
                    }
                }
            }
        }

        // The folders' actions, their glyphs as large as their captions'
        // font calls for, as the dialogs' buttons.
        RowLayout {
            id: rootButtons
            readonly property real glyphSize: root.uiPalette.labelIconSize
            spacing: Kirigami.Units.largeSpacing

            Button {
                objectName: "libraryRootAddButton"
                icon.width: rootButtons.glyphSize
                icon.height: rootButtons.glyphSize
                icon.name: "folder-add"
                text: I18n.i18nc("@action:button", "Add…")
                Accessible.name: I18n.i18nc("@action:button", "Add Library Folder")
                onClicked: root.promptAddLibraryRoot("preferences")
            }

            Button {
                objectName: "libraryRootRenameButton"
                icon.width: rootButtons.glyphSize
                icon.height: rootButtons.glyphSize
                icon.name: "edit-rename"
                text: I18n.i18nc("@action:button", "Rename…")
                enabled: root.currentRoot !== null
                onClicked: root.renameCurrentRoot()
            }

            Button {
                objectName: "libraryRootRescanButton"
                icon.width: rootButtons.glyphSize
                icon.height: rootButtons.glyphSize
                icon.name: "view-refresh"
                text: I18n.i18nc("@action:button", "Rescan")
                enabled: root.currentRoot !== null
                onClicked: root.rescanCurrentRoot()
            }

            Button {
                objectName: "libraryRootRemoveButton"
                icon.width: rootButtons.glyphSize
                icon.height: rootButtons.glyphSize
                // Removing from the list: the files stay on disk.
                icon.name: "list-remove"
                text: I18n.i18nc("@action:button", "Remove")
                enabled: root.currentRoot !== null
                onClicked: root.removeCurrentRoot()
            }
        }
    }

    // Watching is the library's setting, not one of the folders' actions
    // (4 px under their buttons, it read as one).
    Components.FormGroupGap {
        objectName: "libraryWatchGap"
        uiPalette: root.uiPalette
    }

    CheckBox {
        id: watchCheckBox
        objectName: "libraryWatchCheckBox"
        Kirigami.FormData.label: " "
        text: I18n.i18nc("@option:check", "Watch library folders for changes")
        checked: root.settings.value("libraryWatchEnabled")
        onToggled: root.settings.setValue("libraryWatchEnabled", checked)
    }

    Components.FormHelpText {
        objectName: "libraryWatchHelp"
        uiPalette: root.uiPalette
        checkBox: watchCheckBox
        text: I18n.i18nc("@info", "New, changed and removed files appear without a rescan, and the folders "
            + "are rescanned at startup. Folders that can’t be watched, such as network shares, "
            + "are rescanned every 30 minutes instead.")
    }

    CheckBox {
        objectName: "includeVideosCheckBox"
        Kirigami.FormData.label: " "
        text: I18n.i18nc("@option:check", "Include videos in folder scans")
        checked: root.settings.value("includeVideos") === true
        onToggled: root.settings.setValue("includeVideos", checked)
    }

    Components.DialogComboBox {
        objectName: "librarySortComboBox"
        Kirigami.FormData.label: I18n.i18nc("@label:listbox", "Sort albums by:")
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 9, implicitWidth)
        model: [
            I18n.i18nc("@item:inlistbox album sort", "Year"),
            I18n.i18nc("@item:inlistbox album sort", "Title")
        ]
        currentIndex: Math.max(0, Math.min(1, root.settings.value("librarySortMode")))
        onActivated: function(index) { root.settings.setValue("librarySortMode", index) }
    }

    Component {
        id: rootContextMenuComponent

        Components.AppMenu {
            objectName: "libraryRootContextMenu"
            Components.AppMenuItem {
                text: I18n.i18nc("@action:inmenu %1 is the file manager", "Open in %1", root.uiBridge.fileBrowserName || "")
                icon.name: "system-file-manager"
                onTriggered: root.openCurrentRoot()
            }
            Components.AppMenuItem {
                text: I18n.i18nc("@action:inmenu", "Rename…")
                icon.name: "edit-rename"
                onTriggered: root.renameCurrentRoot()
            }
            Components.AppMenuItem {
                text: I18n.i18nc("@action:inmenu", "Rescan")
                icon.name: "view-refresh"
                onTriggered: root.rescanCurrentRoot()
            }
            Components.AppMenuItem {
                objectName: "libraryRootRescanAllMenuItem"
                text: I18n.i18nc("@action:inmenu", "Rescan All Folders")
                // A folder with sync arrows, not Rescan's: the two read apart,
                // and the menu's glyph column has no hole.
                icon.name: "folder-sync"
                onTriggered: root.uiBridge.rescanAllLibraryRoots()
            }
            MenuSeparator {}
            Components.AppMenuItem {
                text: I18n.i18nc("@action:inmenu", "Remove")
                icon.name: "list-remove"
                onTriggered: root.removeCurrentRoot()
            }
        }
    }

    Dialogs.ConfirmDialog {
        id: removeRootConfirmDialog
        objectName: "removeLibraryRootConfirmDialog"
        property string rootPath: ""
        uiPalette: root.uiPalette
        windowRoot: root.windowRoot
        title: I18n.i18nc("@title:window", "Remove Library Folder")
        confirmText: I18n.i18nc("@action:button", "Remove Folder")
        // As the page's Remove button.
        confirmIcon: "list-remove"
        // Its tracks leave the library, so Cancel is the default, as KDE's
        // guidelines ask of an action that destroys: Enter as
        // it shows keeps the folder.
        destructive: true
        onConfirmed: root.uiBridge.removeLibraryRoot(rootPath)
    }
}
