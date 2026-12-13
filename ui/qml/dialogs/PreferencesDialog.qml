// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../preferences" as Preferences
import "../logic/KeyUtils.js" as KeyUtils

// Configure Ferrous: a KDE page list beside the pages, in a window of its
// own, as KConfigDialog. The settings change on OK or Apply, Cancel drops
// what was changed since, and Defaults sets every page back to the
// defaults, to be applied in turn. The library folders and the Last.fm
// account are not settings: they change at once.
Components.DialogWindow {
    id: root

    required property var uiBridge
    required property var spectrogramFftChoices
    required property var promptAddLibraryRoot
    required property var openLibraryRootNameDialog
    // View › Reset Zoom's shortcut, which the Visualization page names.
    property string resetZoomShortcut: ""

    // The page in view: General, the first page, until the user picks
    // another.
    property int pageIndex: root.generalPageIndex
    // General first, as in KDE's applications, then the app's own pages,
    // and the account last.
    readonly property var pages: [
        { title: I18n.i18nc("@title:tab preferences page", "General"), icon: "configure" },
        // The symbolic folder: from 32 px, "folder" is the full-colour one.
        { title: I18n.i18nc("@title:tab preferences page", "Library"), icon: "folder-symbolic" },
        { title: I18n.i18nc("@title:tab preferences page", "Playback"), icon: "media-playback-start" },
        { title: I18n.i18nc("@title:tab preferences page", "Visualization"), icon: "view-media-visualization" },
        { title: I18n.i18nc("@title:tab preferences page", "Last.fm"), icon: Qt.resolvedUrl("../assets/lastfm.svg") }
    ]
    // Kept for the callers that name a page.
    readonly property var pageTitles: root.pages.map(function(page) { return page.title })
    readonly property int generalPageIndex: 0
    readonly property int libraryPageIndex: 1
    readonly property int playbackPageIndex: 2
    readonly property int visualizationPageIndex: 3
    readonly property int lastFmPageIndex: 4

    // What the user changed and has yet to apply.
    readonly property alias settings: settingsState
    readonly property bool modified: settingsState.modified

    // Opens the dialog on page `index`.
    function openPage(index) {
        root.pageIndex = Math.max(0, Math.min(root.pages.length - 1, index))
        root.open()
    }

    function openLastFmPage() {
        root.openPage(root.lastFmPageIndex)
    }

    function openLibraryPage() {
        root.openPage(root.libraryPageIndex)
    }

    // Moves `step` pages on, wrapping around.
    function stepPage(step) {
        const count = root.pages.length
        root.pageIndex = (root.pageIndex + step + count) % count
    }

    function applyChanges() {
        settingsState.apply()
    }

    QtObject {
        id: settingsState
        objectName: "preferencesSettings"

        // The settings of the dialog, by the bridge's property name; each
        // has a setter named "set" and the name with a capital, except
        // for the two audio output settings sent together. Changes
        // wait in `pending` until they are applied.
        readonly property var keys: [
            "libraryWatchEnabled", "includeVideos", "librarySortMode",
            "spectrogramViewMode", "spectrogramDisplayMode", "fftSize", "dbRange",
            "logScale", "spectrogramFrequencyCap", "showSpectrogramScale", "showFrequencyLegend",
            "showSpectrogramCrosshair", "showFps", "spectrogramZoomEnabled",
            "channelButtonsVisibility",
            "viewerFullscreenMode", "showFullscreenTitleStrip", "preventDisplaySleepInFullscreen",
            "showLevelMeter", "stretchShortTracks",
            "lastFmScrobblingEnabled", "lastFmSendScrobblesAtPlayEnd", "lastFmNowPlayingShortTracks",
            "lastFmShowScrobbleProgress",
            "systemMediaControlsEnabled", "audioOutputId", "pauseOnOutputDisconnect",
            "replayGainMode", "replayGainPreampDb", "replayGainUntaggedDb", "showReplayGainInStatusBar"
        ]
        property var pending: ({})
        // Keep the label too if the device disappears before Apply.
        property string pendingOutputName: ""
        readonly property string outputId: value("audioOutputId") || ""
        readonly property string outputName: pending.hasOwnProperty("audioOutputId")
            ? pendingOutputName : (root.uiBridge.audioOutputName || "")
        readonly property var audioDevices: root.uiBridge.audioDevices || []
        readonly property bool outputMissing: outputId !== ""
            && !audioDevices.some(device => device.id === outputId)
        readonly property string outputHelp: {
            if (outputMissing) {
                return I18n.i18nc("@info", "The selected device is unavailable. Ferrous uses the system default.")
            }
            if (outputId && !value("pauseOnOutputDisconnect")) {
                return I18n.i18nc("@info", "Your desktop may still pause playback when the device disconnects.")
            }
            return I18n.i18nc("@info", "This choice affects only Ferrous.")
        }
        readonly property bool modified: Object.keys(settingsState.pending).length > 0
        // The values of a new install, from the bridge.
        readonly property var defaults: root.uiBridge.settingDefaults
            ? root.uiBridge.settingDefaults()
            : ({})
        // Whether every setting shows its default, so Defaults would change
        // nothing.
        readonly property bool atDefaults: {
            for (let i = 0; i < settingsState.keys.length; ++i) {
                const key = settingsState.keys[i]
                if (settingsState.defaults[key] !== undefined
                        && !settingsState.same(settingsState.value(key), settingsState.defaults[key])) {
                    return false
                }
            }
            return true
        }

        function same(a, b) {
            return typeof a === "number" || typeof b === "number"
                ? Math.abs(Number(a) - Number(b)) < 1e-6
                : a === b
        }

        function bridgeValue(key) {
            return root.uiBridge[key]
        }

        // What the dialog shows for `key`: the change waiting to be
        // applied, or the setting as it is.
        function value(key) {
            return settingsState.pending.hasOwnProperty(key)
                ? settingsState.pending[key]
                : settingsState.bridgeValue(key)
        }

        function setValue(key, newValue) {
            const changed = Object.assign({}, settingsState.pending)
            // Selecting the same unavailable output asks to reopen it.
            const reopen = key === "audioOutputId" && outputMissing && newValue === outputId
            if (!reopen && settingsState.same(newValue, settingsState.bridgeValue(key))) {
                delete changed[key]
            } else {
                changed[key] = newValue
            }
            settingsState.pending = changed
        }

        function apply() {
            const changes = settingsState.pending
            // The device and policy take effect together.
            if (changes.hasOwnProperty("audioOutputId") || changes.hasOwnProperty("pauseOnOutputDisconnect")) {
                root.uiBridge.setAudioOutput(outputId, outputId ? outputName : "", value("pauseOnOutputDisconnect"))
            }
            // Cleared first: the bridge takes each value at once, so the
            // controls go on showing it.
            settingsState.pending = ({})
            for (const key in changes) {
                if (key === "audioOutputId" || key === "pauseOnOutputDisconnect") {
                    continue
                }
                const setter = "set" + key.charAt(0).toUpperCase() + key.slice(1)
                root.uiBridge[setter](changes[key])
            }
        }

        function discard() {
            settingsState.pending = ({})
        }

        function restoreDefaults() {
            for (let i = 0; i < settingsState.keys.length; ++i) {
                const key = settingsState.keys[i]
                if (settingsState.defaults[key] !== undefined) {
                    settingsState.setValue(key, settingsState.defaults[key])
                }
            }
        }
    }

    // KConfigDialog's caption: "Configure", with the application's name.
    title: I18n.i18nc("@title:window %1 is the application name", "Configure — %1", "Ferrous")
    // The page list's rows: the icon and the title, with its insets.
    readonly property real pageRowLeftPadding: Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing
    readonly property real pageRowSpacing: Kirigami.Units.largeSpacing + 2
    // The rows' icons are as large as their titles' font calls for: 16 px
    // with the default font, larger with a larger one (they
    // stayed 16 px beside 24 pt titles).
    readonly property real pageIconSize: root.uiPalette.labelIconSize
    // The page list: 176 px, or as wide as its longest title needs.
    readonly property real pageListWidth: {
        let widest = 0
        for (let i = 0; i < root.pages.length; ++i) {
            widest = Math.max(widest, pageTitleMetrics.advanceWidth(root.pages[i].title))
        }
        return Math.max(176, Math.ceil(root.pageRowLeftPadding + root.pageIconSize
            + root.pageRowSpacing + widest + root.pageRowLeftPadding))
    }
    FontMetrics {
        id: pageTitleMetrics
        font: root.uiPalette.baseFont
    }

    // How large Configure opens: 62 grid units wide, about 1120 px, whatever
    // the font, past which the window is only as wide as its pages need
    // with their labels beside their fields (at 24 pt it opened as large as
    // the screen, with most of the shorter pages' room empty); and 45 grid
    // units tall, about 810 px, scaled with the font, within the screen,
    // past which its longer pages scroll. A large font spends height
    // before width: capped at 810 px at 24 pt, Configure opened wider than
    // a 1600 px main window, with two thirds of Visualization out of view
    // and the screen's height unused, and from a narrow one its Library
    // page cut its last setting at the buttons.
    readonly property real openingWidthLimit: Kirigami.Units.gridUnit * 62
    readonly property real openingHeightLimit: root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 45)
    // The pages' height within that, and within the screen, under the
    // buttons.
    readonly property real pagesHeightLimit: Math.min(root.openingHeightLimit, root._roomHeight)
        - preferencesFooter.implicitHeight

    // The pages' height as Configure opens, from each page's whole height:
    // the tallest page's, up to the limit, past which a page scrolls. A
    // page that would scroll by less than two rows has its whole height
    // instead, where the screen has the room: one that scrolled by 8 px hid
    // its last line for nothing, and one that scrolled by a row and a bit
    // cut its last control in half at the buttons. Where the screen hasn't
    // the room, the pages' height leaves it two rows to scroll. Each page
    // fits, or scrolls by two rows or more.
    function pagesOpeningHeight(heights, limit, screenRoom, rowHeight) {
        const sorted = heights.slice().sort(function(a, b) { return a - b })
        const scroll = 2 * rowHeight
        const nearMiss = function(height, room) { return height > room && height < room + scroll }
        let room = Math.min(sorted[sorted.length - 1], limit)
        for (let i = 0; i < sorted.length; ++i) {
            if (!nearMiss(sorted[i], room)) {
                continue
            }
            if (sorted[i] <= screenRoom) {
                room = sorted[i]
                continue
            }
            // Shorter, for this page and then each shorter one.
            room = sorted[i] - scroll
            for (let j = i - 1; j >= 0; --j) {
                if (nearMiss(sorted[j], room)) {
                    room = sorted[j] - scroll
                }
            }
            break
        }
        return Math.max(0, room)
    }

    // 49 grid units wide, or the page list and 39 of them for the pages
    // when the list is wider, scaled with the font, up to the limit above;
    // or wider for every page's wide layout (pagesStack's wideWidth): the
    // labels stay beside the fields, on every page, at one place. A help
    // text wraps in that width rather than widen the window to set it a
    // sentence a line: at 24 pt Playback's help made Configure 1612 px
    // wide, wider than the main window, while the height was spare.
    // As tall as its tallest page laid out at that width, whichever page it
    // opens on, up to the limit, with the buttons under it (pagesStack's
    // openingHeight): every page keeps its height while out of view (#585),
    // and the pages are laid out before the window first shows. The window
    // lays its pages out for the room it has, and the user may make it
    // larger.
    defaultWidth: Math.max(
        Math.min(Math.max(root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 49),
                root.pageListWidth + 1 + root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 39)),
            root.openingWidthLimit),
        root.pageListWidth + 1 + (pagesLoader.item ? pagesLoader.item.wideWidth : 0))
    defaultHeight: Math.ceil(Math.max(pageListPane.implicitHeight,
            pagesLoader.item ? pagesLoader.item.openingHeight : 0)
        + preferencesFooter.implicitHeight)
    sizesToLaidOutContent: true
    // The page list, and a page with room for its widest control.
    minimumWidth: Math.ceil(root.pageListWidth + 1 + Math.max(Kirigami.Units.gridUnit * 20,
        pagesLoader.item ? pagesLoader.item.minimumWidth : 0))
    minimumHeight: Math.ceil(Math.min(root.defaultHeight, Kirigami.Units.gridUnit * 18))

    onAboutToShow: {
        settingsState.discard()
        pagesLoader.active = true
        // Keyboard users start on the page list.
        pageList.forceActiveFocus(Qt.PopupFocusReason)
    }
    // Cancel, Escape and the close button drop what was not applied.
    onRejected: settingsState.discard()
    onAccepted: settingsState.apply()

    // Defaults on the left; OK, Apply and Cancel in KDE's order on the
    // right. A seam between the pages and the buttons.
    footer: Control {
        id: preferencesFooter
        objectName: "preferencesButtons"
        // Each side, which the style's Control sets to its layout margins
        // otherwise; the buttons have the dialogs' inset. As far below the
        // seam as they are above the window's edge.
        leftPadding: 0
        rightPadding: 0
        topPadding: dialogButtons.inset
        bottomPadding: 0
        background: Item {
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: root.uiPalette.seam
            }
        }

        // Enter on Defaults presses it; on the other buttons, the row takes it.
        Keys.onPressed: function(event) {
            if (KeyUtils.isEnter(event) && defaultsButton.activeFocus) {
                event.accepted = true
                if (defaultsButton.enabled) {
                    defaultsButton.clicked()
                }
            }
        }

        contentItem: RowLayout {
            spacing: 0

            Button {
                id: defaultsButton
                objectName: "preferencesDefaultsButton"
                Layout.leftMargin: dialogButtons.inset
                Layout.bottomMargin: dialogButtons.bottomPadding
                icon.width: dialogButtons.glyphSize
                icon.height: dialogButtons.glyphSize
                text: I18n.i18nc("@action:button", "Defaults")
                icon.name: "document-revert"
                enabled: !settingsState.atDefaults
                onClicked: settingsState.restoreDefaults()
            }

            Item { Layout.fillWidth: true }

            Components.DialogButtons {

                id: dialogButtons
                primary: preferencesOkButton
                Button {
                    id: preferencesOkButton
                    objectName: "preferencesOkButton"
                    text: I18n.i18nc("@action:button", "OK")
                    icon.name: "dialog-ok"
                    DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                    onClicked: root.accept()
                }
                Button {
                    objectName: "preferencesApplyButton"
                    text: I18n.i18nc("@action:button", "Apply")
                    icon.name: "dialog-ok-apply"
                    enabled: settingsState.modified
                    DialogButtonBox.buttonRole: DialogButtonBox.ApplyRole
                    onClicked: settingsState.apply()
                }
                Button {
                    objectName: "preferencesCancelButton"
                    text: I18n.i18nc("@action:button", "Cancel")
                    icon.name: "dialog-cancel"
                    DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                    onClicked: root.reject()
                }
            }
        }
    }

    RowLayout {
        id: preferencesContent
        anchors.fill: parent

        // Enter presses the default button, as in KDE's dialogs. The pages'
        // combo boxes pass it on from here too.
        function handleDialogEnter(event, focusItem) {
            return dialogButtons.handleEnter(event, focusItem, root.visible)
        }
        Keys.onPressed: function(event) { handleDialogEnter(event, Window.activeFocusItem) }

        spacing: 0

        Shortcut {
            sequences: ["Ctrl+Tab", "Ctrl+PgDown"]
            enabled: root.visible
            onActivated: root.stepPage(1)
        }

        Shortcut {
            sequences: [StandardKey.PreviousChild, "Ctrl+PgUp"]
            enabled: root.visible
            onActivated: root.stepPage(-1)
        }

        // The page list: Tab reaches it, and the arrow keys move between
        // the pages.
        Rectangle {
            id: pageListPane
            Layout.preferredWidth: root.pageListWidth
            Layout.fillHeight: true
            implicitHeight: pageList.anchors.topMargin + pageList.contentHeight
            color: root.uiPalette.view

            ListView {
                id: pageList
                objectName: "preferencesPageList"
                anchors.fill: parent
                anchors.topMargin: Kirigami.Units.largeSpacing
                model: root.pages
                currentIndex: root.pageIndex
                activeFocusOnTab: true
                keyNavigationEnabled: true
                keyNavigationWraps: false
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                Accessible.role: Accessible.PageTabList
                Accessible.name: I18n.i18nc("@label", "Pages")
                onCurrentIndexChanged: root.pageIndex = currentIndex

                delegate: ItemDelegate {
                    id: pageRow
                    required property int index
                    required property var modelData
                    objectName: "preferencesPage_" + index
                    width: ListView.view.width
                    implicitHeight: root.uiPalette.rowHeight + Kirigami.Units.smallSpacing
                    padding: 0
                    // The style gives every row but a list's last a bottom
                    // padding of its own, which `padding` does not reset:
                    // each row's icon and title were 2 px above the last
                    // one's, off the row's middle.
                    topPadding: 0
                    bottomPadding: 0
                    leftPadding: root.pageRowLeftPadding
                    focusPolicy: Qt.NoFocus
                    text: pageRow.modelData.title
                    highlighted: ListView.isCurrentItem
                    Accessible.role: Accessible.PageTab
                    Accessible.name: pageRow.modelData.title
                    Accessible.selected: pageRow.highlighted
                    onClicked: {
                        root.pageIndex = pageRow.index
                        pageList.forceActiveFocus(Qt.MouseFocusReason)
                    }

                    background: Components.RowBackground {
                        uiPalette: root.uiPalette
                        scrollbarLane: 0
                        hovered: pageRow.hovered
                        selected: pageRow.highlighted
                        active: pageList.activeFocus
                        // The ring only while the keyboard is in use,
                        // as in the app's other lists (the folder list
                        // beside it showed none after a click, this one
                        // always).
                        focused: pageRow.highlighted && pageList.activeFocus && InputModality.keyboard
                    }

                    contentItem: RowLayout {
                        spacing: root.pageRowSpacing

                        Kirigami.Icon {
                            objectName: "preferencesPageIcon"
                            implicitWidth: root.pageIconSize
                            implicitHeight: root.pageIconSize
                            source: pageRow.modelData.icon
                            color: root.uiPalette.text
                            isMask: true
                            Accessible.ignored: true
                        }

                        Label {
                            objectName: "preferencesPageListTitle"
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: pageRow.text
                            color: root.uiPalette.text
                            elide: Text.ElideRight
                            Accessible.ignored: true
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: root.uiPalette.seam
        }

        // The pages' places, made when the dialog first opens, rather than
        // with the window, which then shows sooner. Every page is as large
        // as the room for them, the pages out of view too, so each has its
        // height for the room's width. A page is made as it first shows,
        // and Library and Last.fm, whose rows follow the library's folders
        // and the account, from the start; the others are measured until
        // then (PageMeasure), so the window opens as large as the largest
        // page without making them all before its first frame (#734).
        Loader {
            id: pagesLoader
            objectName: "preferencesPagesLoader"
            Layout.fillWidth: true
            Layout.fillHeight: true
            active: false
            sourceComponent: Component {
                Item {
                    id: pagesStack
                    objectName: "preferencesPages"
                    // The page in view.
                    property int currentIndex: root.pageIndex
                    // The pages' places, in the page list's order.
                    readonly property var pageSlots: [generalSlot, librarySlot, playbackSlot,
                        visualizationSlot, lastFmSlot]
                    // The width that fits every page, and the width for
                    // every page's wide layout.
                    readonly property real minimumWidth: pagesStack.widest("minimumWidth")
                    readonly property real wideWidth: pagesStack.widest("wideWidth")
                    // The tallest page, whole.
                    implicitHeight: pagesStack.widest("wholeHeight")
                    // The pages' height as Configure opens; see
                    // pagesOpeningHeight().
                    readonly property real openingHeight: root.pagesOpeningHeight(
                        pagesStack.pageSlots.map(function(slot) { return slot.wholeHeight }),
                        root.pagesHeightLimit, root._roomHeight - preferencesFooter.implicitHeight,
                        root.uiPalette.rowHeight)
                    // The labels' column of every page: the widest label of
                    // them all, up to a limit that grows with the font,
                    // past which a page with a longer one has a wider
                    // column of its own.
                    readonly property real labelWidth: Math.min(pagesStack.widest("labelWidth"),
                        root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 14))
                    // A page that has been made, for what every page has
                    // around its form, which the measures take.
                    readonly property Item madePage: librarySlot.item

                    function widest(property) {
                        let widest = 0
                        for (let i = 0; i < pagesStack.pageSlots.length; ++i) {
                            widest = Math.max(widest, pagesStack.pageSlots[i][property] || 0)
                        }
                        return widest
                    }

                    Preferences.PreferencesPageSlot {
                        id: generalSlot
                        anchors.fill: parent
                        current: pagesStack.currentIndex === root.generalPageIndex
                        page: Component {
                            Preferences.GeneralPage {
                                sharedLabelWidth: pagesStack.labelWidth
                                objectName: "preferencesGeneralPage"
                                uiPalette: root.uiPalette
                                settings: settingsState
                            }
                        }
                        measure: Component {
                            Preferences.GeneralMeasure {
                                chrome: pagesStack.madePage
                                probes: measureProbes.item
                                sharedLabelWidth: pagesStack.labelWidth
                                uiPalette: root.uiPalette
                                settings: settingsState
                            }
                        }
                    }

                    Preferences.PreferencesPageSlot {
                        id: librarySlot
                        anchors.fill: parent
                        current: pagesStack.currentIndex === root.libraryPageIndex
                        page: Component {
                            Preferences.LibraryPage {
                                sharedLabelWidth: pagesStack.labelWidth
                                objectName: "preferencesLibraryPage"
                                uiBridge: root.uiBridge
                                uiPalette: root.uiPalette
                                settings: settingsState
                                windowRoot: root
                                promptAddLibraryRoot: root.promptAddLibraryRoot
                                openLibraryRootNameDialog: root.openLibraryRootNameDialog
                            }
                        }
                    }

                    Preferences.PreferencesPageSlot {
                        id: playbackSlot
                        anchors.fill: parent
                        current: pagesStack.currentIndex === root.playbackPageIndex
                        page: Component {
                            Preferences.PlaybackPage {
                                sharedLabelWidth: pagesStack.labelWidth
                                objectName: "preferencesPlaybackPage"
                                uiPalette: root.uiPalette
                                settings: settingsState
                            }
                        }
                        measure: Component {
                            Preferences.PlaybackMeasure {
                                chrome: pagesStack.madePage
                                probes: measureProbes.item
                                sharedLabelWidth: pagesStack.labelWidth
                                uiPalette: root.uiPalette
                                settings: settingsState
                            }
                        }
                    }

                    Preferences.PreferencesPageSlot {
                        id: visualizationSlot
                        anchors.fill: parent
                        current: pagesStack.currentIndex === root.visualizationPageIndex
                        page: Component {
                            Preferences.VisualizationPage {
                                sharedLabelWidth: pagesStack.labelWidth
                                objectName: "preferencesVisualizationPage"
                                uiPalette: root.uiPalette
                                settings: settingsState
                                spectrogramFftChoices: root.spectrogramFftChoices
                                resetZoomShortcut: root.resetZoomShortcut
                            }
                        }
                        measure: Component {
                            Preferences.VisualizationMeasure {
                                chrome: pagesStack.madePage
                                probes: measureProbes.item
                                sharedLabelWidth: pagesStack.labelWidth
                                uiPalette: root.uiPalette
                                settings: settingsState
                                spectrogramFftChoices: root.spectrogramFftChoices
                                resetZoomShortcut: root.resetZoomShortcut
                            }
                        }
                    }

                    Preferences.PreferencesPageSlot {
                        id: lastFmSlot
                        anchors.fill: parent
                        current: pagesStack.currentIndex === root.lastFmPageIndex
                        page: Component {
                            Preferences.LastFmPage {
                                sharedLabelWidth: pagesStack.labelWidth
                                objectName: "preferencesLastFmPage"
                                uiBridge: root.uiBridge
                                uiPalette: root.uiPalette
                                settings: settingsState
                            }
                        }
                    }

                    // What the measures take their controls' sizes from,
                    // while a page is still to be made.
                    Loader {
                        id: measureProbes
                        active: !visualizationSlot.made || !generalSlot.made || !playbackSlot.made
                        sourceComponent: Preferences.MeasureProbes {}
                    }
                }
            }
        }
    }
}
