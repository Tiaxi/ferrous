// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../logic/ErrorUtils.js" as ErrorUtils
import "../logic/PathUtils.js" as PathUtils
import "../components" as Components
import "." as Dialogs

// Replace from iTunes, in a window of its own: KWin draws its title bar,
// and it moves and resizes beyond the window it is for, the main window or
// the album art viewer over the whole screen, which it blocks while it
// shows.
Components.DialogWindow {
    id: root

    required property var uiBridge
    // Open the viewer's preview of a candidate row, compared with the current
    // art, or of the current art; each returns whether the preview opened.
    required property var openAlbumArtViewerForSuggestion
    required property var openAlbumArtViewerForCurrentArt
    // Ends the viewer's preview; with true, after Apply, and the applied
    // image when playback has moved on from the album it went to.
    required property var endAlbumArtPreview
    // Where the viewer is, which a question asked from its preview shows
    // over: its window over the whole screen, or the main window's overlay.
    property var previewHost: null

    // Previewing is a step of the dialog: it hides, keeping its results,
    // their scroll position and focus, while the album art viewer shows
    // the candidate, or the current art for -1, and shows again where it was
    // when the viewer goes back to the results.
    property bool previewShown: false
    property int previewIndex: -1
    // The previewed candidate is ready to apply: downloaded, not still
    // loading or failed, and its image decodes. That holds for the
    // candidate, whichever image the viewer shows to compare.
    readonly property bool previewCandidateReady: root.previewShown && root.previewIndex >= 0
        && root.suggestionRowApplicable(root.previewRow)
        && previewCandidateProbe.status === Image.Ready
    property var previewRow: ({})
    property int pendingPreviewIndex: -1
    property int pendingApplyIndex: -1
    property string currentArtworkSource: ""
    property var currentArtworkInfo: ({})
    property real _savedContentY: 0
    property int _savedResultCount: 0

    title: I18n.i18nc("@title:window", "Replace from iTunes")
    // 920 px wide with the default font, and as much wider as a larger font
    // makes the text, up to 1280 px, within the screen: wider left a gulf
    // between the titles and their actions (as at 1964 px at 24 pt), and
    // wider by as much as the inset grows with the font, which took the
    // room from the text; as tall as the current art and five results,
    // which the list shows whole (a fixed 680 px left a framed empty band
    // under them). The user may resize it.
    defaultWidth: Math.min(root.uiPalette.scaledSize(920), 1280)
        + 2 * (root.contentPadding - Kirigami.Units.gridUnit)
    defaultHeight: Math.ceil(2 * root.contentPadding + root.rowHeight + root.headingHeight
        + root.shownResultRows * root.rowHeight + 2 + itunesArtworkFooter.implicitHeight)
    // The current art's row whole, and a result under it.
    minimumWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 24, itunesArtworkFooter.implicitWidth))
    minimumHeight: Math.ceil(2 * root.contentPadding + 2 * currentArtworkRow.Layout.preferredHeight
        + Kirigami.Units.largeSpacing + itunesArtworkFooter.implicitHeight)

    footer: Components.DialogButtons {
        id: itunesArtworkFooter
        primary: itunesArtworkCloseButton

        Button {
            id: itunesArtworkCloseButton
            objectName: "itunesArtworkCloseButton"
            text: I18n.i18nc("@action:button", "Close")
            icon.name: "window-close"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.reject()
        }
    }

    function clearPendingActionState() {
        root.pendingPreviewIndex = -1
        root.pendingApplyIndex = -1
    }

    // The art of the track the suggestions are for. Once playback has moved
    // on to another track, the art that track had when they were searched.
    function targetArtworkSource() {
        const target = root.uiBridge.itunesArtworkTarget || ({})
        const targetPath = target.trackPath || ""
        if (targetPath.length > 0 && targetPath !== (root.uiBridge.currentTrackPath || "")) {
            return target.coverPath || ""
        }
        return root.uiBridge.currentTrackCoverPath || ""
    }

    function refreshCurrentArtworkInfo() {
        root.currentArtworkSource = root.targetArtworkSource()
        const infoSource = PathUtils.pathFromAnyUrl(root.currentArtworkSource)
        if (infoSource.length <= 0) {
            root.currentArtworkInfo = ({})
            return
        }
        root.uiBridge.requestImageFileDetails(root.currentArtworkSource)
        root.currentArtworkInfo = root.uiBridge.cachedImageFileDetails(root.currentArtworkSource) || ({})
    }

    function suggestionRowAt(index) {
        return root.uiBridge.itunesArtworkResultAt(index) || ({})
    }

    function suggestionRowReady(row) {
        return ((row && (row.normalizedPath || "")) || "").length > 0
    }

    function suggestionRowApplicable(row) {
        return root.suggestionRowReady(row)
            && !((row && (row.assetLoading || false)) || false)
            && ((row && (row.assetError || "")) || "").length === 0
    }

    // Shows the candidate at `index`, or the current art for -1, in the
    // album art viewer, and hides the dialog once the viewer shows it. The
    // current art is the art of the album the suggestions are for.
    function showPreview(index) {
        const row = index >= 0 ? root.suggestionRowAt(index) : ({})
        if (index >= 0 ? !root.suggestionRowReady(row) : root.currentArtworkSource.length === 0) {
            return
        }
        const opened = index >= 0
            ? root.openAlbumArtViewerForSuggestion(row, root.currentArtworkSource)
            : root.openAlbumArtViewerForCurrentArt(root.currentArtworkSource)
        if (!opened) {
            return
        }
        root.clearPendingActionState()
        root._savedContentY = itunesArtworkResultsView.contentY
        root._savedResultCount = itunesArtworkResultsView.count
        root.previewIndex = index
        root.previewRow = row
        root.previewShown = true
        root.reject()
    }

    // The viewer went back to the results: the dialog shows again where it
    // was, with the focus on the Preview button that was pressed.
    function showAgainAfterPreview() {
        if (!root.previewShown) {
            return
        }
        root.previewShown = false
        root.open()
        if (itunesArtworkResultsView.count === root._savedResultCount) {
            itunesArtworkResultsView.contentY = root._savedContentY
        }
        const button = root.previewIndex >= 0
            ? ((itunesArtworkResultsView.itemAtIndex(root.previewIndex) || {}).previewButton || null)
            : currentArtworkPreviewButton
        if (button) {
            button.forceActiveFocus(Qt.OtherFocusReason)
        }
    }

    // Apply in the viewer's preview.
    function applyPreviewedSuggestion() {
        if (!root.previewCandidateReady) {
            return
        }
        root.applySuggestion(root.previewIndex)
    }

    // After Apply of the suggestion at `index`: the dialog closes, and a
    // viewer showing its preview goes on to show the applied cover: the
    // playing album's art, which becomes it, or, once playback has moved on
    // to another album, the applied image itself.
    function finishAfterApply(index) {
        if (!root.previewShown) {
            root.accept()
            return
        }
        const targetPath = (root.uiBridge.itunesArtworkTarget || ({})).trackPath || ""
        const movedOn = targetPath.length > 0 && targetPath !== (root.uiBridge.currentTrackPath || "")
        const appliedRow = root.suggestionRowAt(index)
        root.previewShown = false
        root.endAlbumArtPreview(true, movedOn ? (appliedRow.normalizedUrl || "") : "")
        root.clearAfterClose()
    }

    function clearAfterClose() {
        root.clearPendingActionState()
        // Its suggestion goes with the suggestions cleared here.
        replaceCoverConfirmDialog.dismiss()
        root.uiBridge.clearItunesArtworkSuggestions()
        root.previewIndex = -1
        root.previewRow = ({})
    }

    function requestSuggestionPreview(index) {
        const row = root.suggestionRowAt(index)
        if (root.suggestionRowReady(row)) {
            root.showPreview(index)
            return
        }
        root.pendingApplyIndex = -1
        root.pendingPreviewIndex = index
        root._savedContentY = itunesArtworkResultsView.contentY
        root._savedResultCount = itunesArtworkResultsView.count
        root.uiBridge.prepareItunesArtworkSuggestion(index)
    }

    // Applying overwrites the album's cover, which Ferrous keeps no copy
    // of, so it asks first when the album has one. The suggestion goes to
    // the album it was searched for, which the question names, also if
    // playback moves on while it is asked.
    function applySuggestion(index) {
        const target = root.uiBridge.itunesArtworkTarget || ({})
        if ((target.coverPath || "").length === 0) {
            root.uiBridge.applyItunesArtworkSuggestion(index)
            root.finishAfterApply(index)
            return
        }
        replaceCoverConfirmDialog.suggestionIndex = index
        replaceCoverConfirmDialog.suggestion = root.suggestionRowAt(index)
        // Over the viewer during its preview, else over this dialog.
        replaceCoverConfirmDialog.windowRoot = root.previewShown && root.previewHost && root.previewHost.Window.window
            ? root.previewHost.Window.window : root
        replaceCoverConfirmDialog.message = (target.album || "").length > 0
            ? ((target.artist || "").length > 0
                ? I18n.i18nc("@info album, artist", "Replace the album art of \u201c%1\u201d by %2?",
                    target.album, target.artist)
                : I18n.i18nc("@info", "Replace the album art of \u201c%1\u201d?", target.album))
            : I18n.i18nc("@info", "Replace the current album art with this artwork?")
        replaceCoverConfirmDialog.open()
    }

    // Whether the target's cover, as targetArtworkSource() picks it, is a
    // folder image under a name that holds a cover, by the backend's rule;
    // undefined while the backend has not said.
    function targetCoverNamed() {
        const target = root.uiBridge.itunesArtworkTarget || ({})
        const targetPath = target.trackPath || ""
        if (targetPath.length > 0 && targetPath !== (root.uiBridge.currentTrackPath || "")) {
            return target.coverNamed
        }
        return root.uiBridge.currentTrackCoverNamed
    }

    // What Replace does with the current art, as the backend applies it
    // (artwork::apply_artwork_to_track), which picks the cover the art
    // shows as Ferrous shows it (metadata: a folder's JPEG or PNG first):
    // with art embedded in the tracks, it embeds the new art ("embed");
    // with a folder image named as a cover, such as cover.jpg, it
    // overwrites that file ("overwrite"); with another folder image, such
    // as back.jpg, it adds a cover file beside it, which stays ("add").
    // Empty when the dialog can't tell, as before the backend has said
    // whether the image has a cover's name, or before its details came.
    function replaceOutcomeCase() {
        if ((root.currentArtworkSource || "").length === 0) {
            return ""
        }
        const named = root.targetCoverNamed()
        const embedded = (root.currentArtworkInfo || ({})).embeddedCover
        if (embedded === true) {
            return "embed"
        }
        if (named === true) {
            return "overwrite"
        }
        if (named === false && embedded === false) {
            return "add"
        }
        return ""
    }

    function requestSuggestionApply(index) {
        const row = root.suggestionRowAt(index)
        if (root.suggestionRowReady(row)) {
            root.pendingPreviewIndex = -1
            root.pendingApplyIndex = -1
            root.applySuggestion(index)
            return
        }
        root.pendingPreviewIndex = -1
        root.pendingApplyIndex = index
        root._savedContentY = itunesArtworkResultsView.contentY
        root._savedResultCount = itunesArtworkResultsView.count
        root.uiBridge.prepareItunesArtworkSuggestion(index)
    }

    function processPendingSuggestionAction() {
        if (!root.visible) {
            return
        }
        if (root.pendingApplyIndex >= 0) {
            const applyRow = root.suggestionRowAt(root.pendingApplyIndex)
            if (root.suggestionRowReady(applyRow)) {
                const resolvedIndex = root.pendingApplyIndex
                root.clearPendingActionState()
                root.applySuggestion(resolvedIndex)
                return
            }
            if ((((applyRow && (applyRow.assetError || "")) || "").length > 0)
                    && !((applyRow && (applyRow.assetLoading || false)) || false)) {
                root.pendingApplyIndex = -1
            }
        }
        if (root.pendingPreviewIndex >= 0) {
            const previewRow = root.suggestionRowAt(root.pendingPreviewIndex)
            if (root.suggestionRowReady(previewRow)) {
                root.showPreview(root.pendingPreviewIndex)
                return
            }
            if ((((previewRow && (previewRow.assetError || "")) || "").length > 0)
                    && !((previewRow && (previewRow.assetLoading || false)) || false)) {
                root.pendingPreviewIndex = -1
            }
        }
    }

    // Opened anew, also from the viewer's menu during a preview, it has no
    // preview; shown again after one, it already has none.
    onAboutToShow: root.previewShown = false

    onOpenedChanged: {
        if (root.opened) {
            root.clearPendingActionState()
            root.refreshCurrentArtworkInfo()
        }
    }

    // Hidden for a preview, it keeps its results and where it is.
    onClosed: {
        if (!root.previewShown) {
            root.clearAfterClose()
        }
    }

    Connections {
        target: root.uiBridge

        function onItunesArtworkChanged() {
            if (root.previewShown && root.previewIndex >= 0) {
                root.previewRow = root.suggestionRowAt(root.previewIndex)
            }
            root.processPendingSuggestionAction()
            Qt.callLater(() => {
                if (itunesArtworkResultsView.count === root._savedResultCount) {
                    itunesArtworkResultsView.contentY = root._savedContentY
                }
            })
        }

        function onSnapshotChanged() {
            if (root.visible) {
                root.refreshCurrentArtworkInfo()
            }
        }

        function onImageFileDetailsChanged(path) {
            const infoSource = PathUtils.pathFromAnyUrl(root.currentArtworkSource || "")
            if (!root.visible || infoSource.length <= 0 || path !== infoSource) {
                return
            }
            root.currentArtworkInfo = root.uiBridge.cachedImageFileDetails(root.currentArtworkSource) || ({})
        }
    }

    // The rows' grid, shared by the current art and the results: a
    // thumbnail at the search palette's side inset, the text 12 px after
    // it, and the actions at the end. The thumbnail is 64 px, or half as
    // tall again as the title and its line of details with a larger font
    // (a fixed 64 px stood beside 92 px of text at 24 pt).
    readonly property real sideInset: 16
    readonly property real thumbnailSize: Math.max(64, Math.round(1.5 * (2 * lineMetrics.implicitHeight + 2)))
    readonly property real rowPadding: 8
    readonly property real textX: root.sideInset + root.thumbnailSize + 12
    // The actions' column: Preview and Apply 8 px apart, and the text at
    // least 16 px clear of them, in the buttons' own sizes. They are flat
    // push buttons, which the style draws in the general font, as the text
    // and Close: it draws a ToolButton's caption in the toolbar font, which
    // KDE sets apart, so at 24 pt they stayed at 10 pt. Their glyphs are as
    // large as the captions' font calls for, Kirigami's size for labels:
    // 16 px with the default font, larger with a larger one (a fixed 16 px
    // stood beside 24 pt captions).
    readonly property real actionIconSize: root.uiPalette.labelIconSize
    readonly property real actionSpacing: Kirigami.Units.largeSpacing
    readonly property real textActionsGap: 16
    // A row, the current art's or a result's: the thumbnail, or the title
    // and up to two lines of details, or the buttons, whichever is
    // tallest, with 8 px above and below; 80 px with the default font,
    // where the thumbnail is the tallest.
    readonly property real rowHeight: Math.max(root.thumbnailSize, 3 * lineMetrics.implicitHeight + 2,
        applyMetrics.implicitHeight) + 2 * root.rowPadding
    // What the search found, on a line with 8 px above and below.
    readonly property real headingHeight: lineMetrics.implicitHeight + 2 * Kirigami.Units.largeSpacing
    // The results the dialog opens tall enough for; more scroll.
    readonly property int shownResultRows: 5
    // The rows' secondary line: the details of an image, in plain words,
    // such as "1,200 × 1,200 px · JPEG · 412 KiB": the size as the art
    // viewer's details give it, with the locale's thousands separator.
    function imageDetailsText(info) {
        if (!info) {
            return ""
        }
        const width = Number(info.width || 0)
        const height = Number(info.height || 0)
        return [
            width > 0 && height > 0
                ? I18n.i18nc("@info image size, width × height", "%1 × %2 px",
                    width.toLocaleString(Qt.locale(), "f", 0), height.toLocaleString(Qt.locale(), "f", 0))
                : "",
            info.format || info.extension || "",
            root.fileSizeText(info)
        ].filter(Boolean).join(" · ")
    }

    // The file's size, such as "412 KiB", without the exact byte count
    // that the details' fileSizeText adds.
    function fileSizeText(info) {
        const bytes = Number(info.fileSizeBytes)
        if (!(info.fileSizeBytes !== undefined && bytes >= 0)) {
            return info.fileSizeText || ""
        }
        const units = ["B", "KiB", "MiB", "GiB", "TiB"]
        let scaled = bytes
        let unit = 0
        while (scaled >= 1024 && unit < units.length - 1) {
            scaled /= 1024
            ++unit
        }
        return I18n.i18nc("@info file size: size, unit such as MiB", "%1 %2",
            scaled.toLocaleString(Qt.locale(), "f", unit === 0 || scaled >= 10 ? 0 : 1), units[unit])
    }

    // A row's thumbnail: the image fitted in the rows' square, or a quiet
    // placeholder without one.
    component ArtworkThumbnail: Item {
        property alias source: thumbnailImage.source
        // Decoded at the rows' size at any size it is drawn, so one image
        // serves the row and the question's smaller thumbnail of it.

        width: root.thumbnailSize
        height: root.thumbnailSize

        Image {
            id: thumbnailImage
            anchors.fill: parent
            fillMode: Image.PreserveAspectFit
            sourceSize.width: Math.ceil(root.thumbnailSize * Screen.devicePixelRatio)
            sourceSize.height: Math.ceil(root.thumbnailSize * Screen.devicePixelRatio)
            smooth: true
            asynchronous: true
            cache: true
            visible: source.toString().length > 0
        }

        Kirigami.Icon {
            anchors.centerIn: parent
            width: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.smallMedium)
            height: width
            visible: !thumbnailImage.visible
            source: "image-missing"
            isMask: true
            color: root.uiPalette.textTertiary
        }
    }

    // One case of Replace Album Art, when the dialog can't tell which
    // applies: the condition in the text's ink, then what Replace does,
    // secondary, both regular, so the question stays the only semibold
    // line, as in every other confirmation.
    component ReplaceCoverCase: ColumnLayout {
        id: replaceCoverCase
        property string lead: ""
        property string outcome: ""
        Layout.fillWidth: true
        spacing: 2

        Label {
            objectName: replaceCoverCase.objectName + "Lead"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: root.uiPalette.text
            textFormat: Text.PlainText
            text: replaceCoverCase.lead
        }

        Label {
            objectName: replaceCoverCase.objectName + "Outcome"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: root.uiPalette.textSecondary
            textFormat: Text.PlainText
            text: replaceCoverCase.outcome
        }
    }

    // A row's text: the title, elided, then the secondary line, which
    // wraps to a second line where it does not fit, as with a large font
    // (the artist and "Loading high-resolution artwork…" elided at
    // 24 pt), and elides past that, with the whole of it in a tooltip.
    component ArtworkText: Column {
        property string title: ""
        // Semibold for the dialog's lead, the current art's; a result's
        // is regular.
        property int titleWeight: Font.Normal
        property string details: ""
        property color detailsColor: root.uiPalette.textSecondary
        property string titleObjectName: ""
        property string detailsObjectName: ""

        spacing: 2

        Label {
            objectName: parent.titleObjectName
            width: parent.width
            textFormat: Text.PlainText
            text: parent.title
            font.weight: parent.titleWeight
            color: root.uiPalette.text
            elide: Text.ElideRight
        }

        Label {
            id: detailsLabel
            objectName: parent.detailsObjectName
            width: parent.width
            visible: text.length > 0
            textFormat: Text.PlainText
            text: parent.details
            color: parent.detailsColor
            font.features: root.uiPalette.tabularFigures
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            ToolTip.text: text
            ToolTip.visible: detailsHover.hovered && truncated
            ToolTip.delay: Kirigami.Units.toolTipDelay

            HoverHandler {
                id: detailsHover
            }
        }
    }

    // Measures Apply, so the current art's Preview lines up with the
    // results' Preview, which Apply follows.
    Button {
        id: applyMetrics
        visible: false
        flat: true
        Kirigami.MnemonicData.enabled: false
        display: AbstractButton.TextBesideIcon
        icon.width: root.actionIconSize
        icon.height: root.actionIconSize
        icon.name: "dialog-ok-apply"
        text: I18n.i18nc("@action:button", "Apply")
    }

    // Measures a line of the rows' text, before there is a row.
    Label {
        id: lineMetrics
        visible: false
        textFormat: Text.PlainText
        text: "X"
    }

    ColumnLayout {
        id: itunesArtworkContent
        objectName: "itunesArtworkContent"
        anchors.fill: parent
        anchors.margins: root.contentPadding
        spacing: 0

        // Decodes the previewed candidate, small, on a worker thread: one
        // that does not decode cannot be applied.
        Image {
            id: previewCandidateProbe
            visible: false
            source: root.previewShown && root.previewIndex >= 0
                ? ((root.previewRow && root.previewRow.normalizedUrl) || "") : ""
            sourceSize.width: 32
            sourceSize.height: 32
            asynchronous: true
            cache: false
        }

        // The current art, on the rows' grid above the results, with no
        // frame of its own: the dialog's first line in every state.
        Item {
            id: currentArtworkRow
            objectName: "itunesArtworkCurrentRow"
            Layout.fillWidth: true
            Layout.preferredHeight: root.rowHeight

            ArtworkThumbnail {
                id: currentArtworkThumbnail
                objectName: "itunesArtworkCurrentThumbnail"
                // The frame's 1 px edge, then the results' inset.
                x: 1 + root.sideInset
                y: Math.round((parent.height - height) / 2)
                source: root.currentArtworkSource
            }

            ArtworkText {
                id: currentArtworkText
                x: 1 + root.textX
                y: Math.round((parent.height - height) / 2)
                // The lead in every state, as the other dialogs' first
                // line: what there is, apart from what is offered (it had
                // the weight of every result's title).
                titleWeight: Font.DemiBold
                width: Math.max(0, currentArtworkPreviewButton.x - root.textActionsGap - x)
                titleObjectName: "itunesArtworkCurrentTitle"
                detailsObjectName: "itunesArtworkCurrentDetails"
                title: I18n.i18nc("@label", "Current album art")
                // Under the lead, which has said what it is: neither line
                // says it again.
                details: (root.currentArtworkSource || "").length === 0
                    ? I18n.i18nc("@info after the title Current album art", "This track has no album art.")
                    : (Object.keys(root.currentArtworkInfo || {}).length === 0
                        ? I18n.i18nc("@info after the title Current album art", "Image details aren’t available.")
                        : root.imageDetailsText(root.currentArtworkInfo))
            }

            // While there are no results, a line under the row, in the
            // results' frame's ink (the rows' hairline, drawn on the view,
            // all but vanishes on the window's colour), on the row's inset
            // at both ends: Preview, in the results' column with nothing
            // after it, reads as the cover's (it floated 117 px in from the
            // edge). It began at the text, which left the cover apart from
            // the row it heads.
            Rectangle {
                objectName: "itunesArtworkCurrentRowHairline"
                visible: !resultsFrame.framed
                x: 1 + root.sideInset
                width: parent.width - 2 * x
                anchors.bottom: parent.bottom
                height: 1
                color: root.uiPalette.seam
            }

            // In the column of the results' Preview, before Apply's, whether
            // it has rows, searches, found nothing or failed: a button that
            // stays where it is as the search ends (with no rows it went to
            // the content's edge, 109 px, in one frame).
            Button {
                id: currentArtworkPreviewButton
                objectName: "itunesArtworkCurrentPreviewButton"
                // No Alt shortcut: the rows repeat Preview and Apply, which would
                // each take another letter, and a hidden button has none, so
                // Apply's measure would differ from the rows' by the mnemonic.
                Kirigami.MnemonicData.enabled: false
                x: parent.width - 1 - root.sideInset - applyMetrics.implicitWidth - root.actionSpacing - width
                y: Math.round((parent.height - height) / 2)
                flat: true
                display: AbstractButton.TextBesideIcon
                icon.width: root.actionIconSize
                icon.height: root.actionIconSize
                icon.name: "view-preview"
                text: I18n.i18nc("@action:button", "Preview")
                // Hidden, it takes no click: one more, as it hides, would
                // act again.
                enabled: (root.currentArtworkSource || "").length > 0 && root.opened
                onClicked: root.showPreview(-1)
            }
        }

        // What the search found, over the results it is about: on the rows'
        // inset, 8 px clear of the current art above and the results' frame
        // below. The count is a label of its own, semibold in the text's
        // colour, and after it, secondary, when the full-size images
        // download (one secondary sentence held both, the count lost in it);
        // under the count where the two don't fit on a line (beside it, the
        // note wrapped to a narrow column).
        GridLayout {
            id: resultsHeading
            objectName: "itunesArtworkResultsHeading"
            readonly property bool oneLine: Math.ceil(resultCount.implicitWidth) + Kirigami.Units.largeSpacing
                + Math.ceil(downloadNote.implicitWidth) <= resultsHeading.width
            columns: resultsHeading.oneLine ? 2 : 1
            Layout.fillWidth: true
            Layout.leftMargin: 1 + root.sideInset
            Layout.rightMargin: 1 + root.sideInset
            Layout.topMargin: Kirigami.Units.largeSpacing
            Layout.bottomMargin: Kirigami.Units.largeSpacing
            visible: itunesArtworkResultsView.count > 0 && resultCount.text.length > 0
            columnSpacing: Kirigami.Units.largeSpacing
            rowSpacing: 0

            Label {
                id: resultCount
                objectName: "itunesArtworkResultCount"
                // On the note's first line, which starts on a whole pixel.
                Layout.alignment: Qt.AlignLeft | Qt.AlignTop
                Layout.preferredWidth: Math.ceil(implicitWidth)
                textFormat: Text.PlainText
                text: root.uiBridge.itunesArtworkStatusText || ""
                font.weight: Font.DemiBold
                color: root.uiPalette.text
            }
            Label {
                id: downloadNote
                objectName: "itunesArtworkDownloadNote"
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignLeft | Qt.AlignTop
                textFormat: Text.PlainText
                // Only the small previews come with the results, said in
                // words rather than "loads on preview/apply".
                text: I18n.i18ncp("@info after the count of suggestions",
                    "Its full-size image downloads when you preview or apply it.",
                    "Full-size images download when you preview or apply one.",
                    itunesArtworkResultsView.count)
                color: root.uiPalette.textSecondary
                wrapMode: Text.Wrap
            }
        }

        // The results: a flat list on the view colour, in the view's frame,
        // with a hairline between rows. The frame ends at the last row, and
        // the window's room below the rows stays its own colour; with more
        // rows than room, they scroll. Searching, or with nothing found,
        // there is no frame, only a placeholder message on the dialog's own
        // colour (rather than an empty well framing the message).
        Rectangle {
            id: resultsFrame
            objectName: "itunesArtworkResultsFrame"
            readonly property bool framed: itunesArtworkResultsView.count > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: resultsFrame.framed ? resultsFrame.Layout.maximumHeight : 0
            Layout.maximumHeight: resultsFrame.framed
                ? itunesArtworkResultsView.count * root.rowHeight + 2 : Number.POSITIVE_INFINITY
            Layout.topMargin: resultsFrame.framed ? 0 : Kirigami.Units.smallSpacing
            color: resultsFrame.framed ? root.uiPalette.view : "transparent"
            border.width: resultsFrame.framed ? 1 : 0
            border.color: root.uiPalette.seam

            ListView {
                id: itunesArtworkResultsView
                objectName: "itunesArtworkResultsView"
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                spacing: 0
                boundsBehavior: Flickable.StopAtBounds
                model: root.uiBridge.itunesArtworkResults
                visible: count > 0

                ScrollBar.vertical: Components.LaneScrollBar {
                    id: itunesArtworkScrollBar
                    uiPalette: root.uiPalette
                }

                delegate: Item {
                    id: suggestionRow
                    required property int index
                    required property var modelData
                    readonly property Item previewButton: suggestionPreviewButton
                    readonly property bool assetLoading: (modelData && (modelData.assetLoading || false)) || false
                    readonly property string assetError: (modelData && (modelData.assetError || "")) || ""
                    readonly property string artistName: (modelData && (modelData.artistName || "")) || ""

                    objectName: "itunesArtworkResultRow"
                    width: ListView.view.width
                    height: root.rowHeight

                    ArtworkThumbnail {
                        objectName: "itunesArtworkResultThumbnail"
                        x: root.sideInset
                        y: Math.round((parent.height - height) / 2)
                        source: (suggestionRow.modelData && (suggestionRow.modelData.previewSource || "")) || ""
                    }

                    // The secondary line: the artist and the image's
                    // details; while the full-size image loads, that;
                    // when it failed, why.
                    ArtworkText {
                        id: suggestionText
                        x: root.textX
                        y: Math.round((parent.height - height) / 2)
                        width: Math.max(0, suggestionActions.x - root.textActionsGap - x)
                        titleObjectName: "itunesArtworkResultTitle"
                        detailsObjectName: "itunesArtworkResultDetails"
                        title: (suggestionRow.modelData && (suggestionRow.modelData.albumTitle || "")) || ""
                        details: suggestionRow.assetError.length > 0 && !suggestionRow.assetLoading
                            ? suggestionRow.assetError
                            : [suggestionRow.artistName, suggestionRow.assetLoading
                                ? I18n.i18nc("@label", "Loading full-size image…")
                                : root.imageDetailsText(suggestionRow.modelData)]
                                .filter(Boolean).join(" · ")
                        detailsColor: suggestionRow.assetError.length > 0 && !suggestionRow.assetLoading
                            ? root.uiPalette.negative : root.uiPalette.textSecondary
                    }

                    // Preview, then Apply, the row's main action, at its end:
                    // on the rows' inset, which holds the scroll bar's lane
                    // whether the bar shows or not, so a sixth result moves
                    // no column.
                    Row {
                        id: suggestionActions
                        objectName: "itunesArtworkResultActions"
                        x: parent.width - root.sideInset - width
                        y: Math.round((parent.height - height) / 2)
                        spacing: root.actionSpacing

                        Button {
                            id: suggestionPreviewButton
                            objectName: "itunesArtworkPreviewButton"
                            Kirigami.MnemonicData.enabled: false
                            flat: true
                            display: AbstractButton.TextBesideIcon
                            icon.width: root.actionIconSize
                            icon.height: root.actionIconSize
                            icon.name: "view-preview"
                            text: I18n.i18nc("@action:button", "Preview")
                            enabled: !suggestionRow.assetLoading && root.opened
                            onClicked: root.requestSuggestionPreview(suggestionRow.index)
                        }

                        Button {
                            id: suggestionApplyButton
                            objectName: "itunesArtworkApplyButton"
                            Kirigami.MnemonicData.enabled: false
                            flat: true
                            display: AbstractButton.TextBesideIcon
                            icon.width: root.actionIconSize
                            icon.height: root.actionIconSize
                            icon.name: "dialog-ok-apply"
                            text: I18n.i18nc("@action:button", "Apply")
                            enabled: !suggestionRow.assetLoading && root.opened
                            onClicked: root.requestSuggestionApply(suggestionRow.index)
                        }
                    }

                    // The hairline to the next row, from the text's left edge
                    // to the row's end, so the thumbnails stand in a column
                    // of their own (not under them, from the frame's
                    // edge).
                    Rectangle {
                        objectName: "itunesArtworkResultHairline"
                        visible: suggestionRow.index < itunesArtworkResultsView.count - 1
                        anchors.left: parent.left
                        anchors.leftMargin: root.textX
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: root.uiPalette.hairline
                    }
                }
            }

            // Searching, or nothing found: what the search says, a little
            // above the middle of where the results would be, under a slot
            // with the busy indicator while it searches. The slot stays, so
            // the first line keeps its baseline as the search ends, and the
            // lines after it grow downwards. A search that ends without
            // results says how in a semibold heading, the window's whole
            // answer, with the words under it in the secondary colour:
            // finding nothing under the search's glyph in the secondary
            // colour, and a failure, with the system's words, under
            // the error glyph in the negative colour (a lone secondary line
            // under a 32 px glyph was under-scaled for the window's
            // answer). No frame, as no results are there. Built from its
            // parts: Kirigami.PlaceholderMessage's selectable text brings
            // Copy and Select All actions that would take Ctrl+C and Ctrl+A
            // from the Edit menu's.
            ColumnLayout {
                id: placeholder
                objectName: "itunesArtworkPlaceholder"
                readonly property bool searching: root.uiBridge.itunesArtworkLoading === true
                readonly property bool failed: !placeholder.searching && root.uiBridge.itunesArtworkFailed === true
                // The slot and one line: what is placed, whatever follows
                // the line (centred whole, finding nothing was 22 px above
                // searching, and the failure's heading 11 px): searching's
                // line, or the heading of what the search found.
                readonly property real firstLineBottom: glyphSlot.Layout.preferredHeight + placeholder.spacing
                    + lineMetrics.implicitHeight
                anchors.horizontalCenter: parent.horizontalCenter
                // 3 grid units above the middle, room permitting.
                y: Math.round(Math.max(0, Math.min(parent.height - placeholder.height,
                    (parent.height - placeholder.firstLineBottom) / 2 - 3 * Kirigami.Units.gridUnit)))
                width: Math.min(parent.width - 4 * Kirigami.Units.gridUnit, root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 24))
                spacing: Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing
                visible: itunesArtworkResultsView.count === 0
                    && (placeholder.searching || placeholderMessage.text.length > 0)

                // The state's one glyph: 48 px with the default font and
                // larger with a larger one, as the text under it (a fixed
                // 32 px stood over 24 pt text, and 32 px was small for the
                // window's whole answer). Each draws two thirds of the
                // slot across, as the style's spinner draws its cog, and
                // only a failure is in the negative colour; searching and
                // finding nothing are in the secondary ink, as their lines
                // are (the error's ring stood larger, three quarters
                // across, and the cog was in the text's ink).
                Item {
                    id: glyphSlot
                    objectName: "itunesArtworkGlyphSlot"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.large)
                    Layout.preferredHeight: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.large)

                    // The style's spinner, its symbolic glyph in the
                    // secondary ink.
                    BusyIndicator {
                        objectName: "itunesArtworkBusyIndicator"
                        anchors.fill: parent
                        running: placeholder.searching
                        visible: running
                        Kirigami.Theme.inherit: false
                        Kirigami.Theme.textColor: root.uiPalette.textSecondary
                    }

                    // A failed search's glyph, in the spinner's place and
                    // drawn size: an error's, the ring with a cross in the
                    // negative colour, as the status bar and Recent Issues
                    // draw every error (the warning's triangle in that
                    // colour told the two apart by colour alone). The ring
                    // fills three quarters of its square, so the square is
                    // eight ninths of the slot, around its middle (by
                    // whole pixels on each side, so that it stays sharp).
                    Kirigami.Icon {
                        objectName: "itunesArtworkFailureIcon"
                        anchors.centerIn: parent
                        width: parent.width - 2 * Math.round(parent.width / 18)
                        height: width
                        roundToIconSize: false
                        visible: placeholder.failed
                        source: Qt.resolvedUrl("../assets/" + ErrorUtils.glyphAsset(ErrorUtils.GlyphError))
                        isMask: true
                        color: ErrorUtils.glyphColor(ErrorUtils.GlyphError, root.uiPalette)
                        Accessible.ignored: true
                    }

                    // Nothing to show: the search's glyph, in the same
                    // place, size and ink.
                    Kirigami.Icon {
                        objectName: "itunesArtworkNothingFoundIcon"
                        anchors.fill: parent
                        visible: !placeholder.searching && !placeholder.failed
                        source: "edit-find"
                        isMask: true
                        color: root.uiPalette.textSecondary
                        Accessible.ignored: true
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing

                    // Searching has none: its line says it all.
                    Label {
                        objectName: "itunesArtworkPlaceholderHeading"
                        Layout.fillWidth: true
                        visible: !placeholder.searching
                        textFormat: Text.PlainText
                        text: placeholder.failed
                            ? I18n.i18nc("@info", "Couldn\u2019t search iTunes")
                            : I18n.i18nc("@info", "No artwork found")
                        font.weight: Font.DemiBold
                        color: root.uiPalette.text
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        // A failure's status in a sentence, as the bridge has
                        // it; finding nothing's is the line under it.
                        Accessible.description: placeholder.failed ? (root.uiBridge.itunesArtworkStatusText || "") : ""
                    }

                    Label {
                        id: placeholderMessage
                        objectName: "itunesArtworkPlaceholderMessage"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        textFormat: Text.PlainText
                        text: placeholder.failed
                            ? (root.uiBridge.itunesArtworkErrorText || "")
                            : (root.uiBridge.itunesArtworkStatusText || "")
                        color: root.uiPalette.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        // The room under the results' frame, when they leave some.
        Item {
            objectName: "itunesArtworkResultsRoom"
            visible: resultsFrame.framed
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }

    Dialogs.ConfirmDialog {
        id: replaceCoverConfirmDialog
        objectName: "replaceCoverConfirmDialog"
        property int suggestionIndex: -1
        // The suggestion's row, as it was resolved when the question asked.
        property var suggestion: ({})
        // Over this dialog, or over the viewer during its preview: see
        // applySuggestion().
        uiPalette: root.uiPalette
        windowRoot: root
        title: I18n.i18nc("@title:window", "Replace Album Art")

        // What was chosen, under the question, which covers the row it
        // came from: that row's thumbnail, title and artist. Display only.
        RowLayout {
            objectName: "replaceCoverChosen"
            Layout.fillWidth: true
            spacing: Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing

            ArtworkThumbnail {
                objectName: "replaceCoverChosenThumbnail"
                readonly property int side: root.uiPalette.scaledSize(48)
                Layout.preferredWidth: side
                Layout.preferredHeight: side
                source: replaceCoverConfirmDialog.suggestion.previewSource || ""
                Accessible.ignored: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                // The thumbnail's role, small and secondary above its
                // title: unlabelled, the image could be read as the art
                // being replaced rather than the art Replace puts in.
                Label {
                    objectName: "replaceCoverChosenRole"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@label the image below replaces the current album art", "New album art")
                    font.pointSize: root.uiPalette.smallPointSize
                    color: root.uiPalette.textSecondary
                    wrapMode: Text.Wrap
                }

                Label {
                    objectName: "replaceCoverChosenTitle"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    textFormat: Text.PlainText
                    text: replaceCoverConfirmDialog.suggestion.albumTitle || ""
                    color: root.uiPalette.text
                    wrapMode: Text.Wrap
                }

                Label {
                    objectName: "replaceCoverChosenArtist"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    textFormat: Text.PlainText
                    text: replaceCoverConfirmDialog.suggestion.artistName || ""
                    color: root.uiPalette.textSecondary
                    wrapMode: Text.Wrap
                }
            }
        }

        // What Replace does, as the backend applies it: see
        // replaceOutcomeCase(). One paragraph, secondary, says the outcome
        // that applies, naming the file it overwrites or adds a cover file
        // beside (two cases with semibold conditions made the reader work
        // out which applied, and outranked the question). All of it is in
        // the folder of the track the art was searched for, and embedding
        // writes the tracks there with the album's tag, no other folder's.
        readonly property string outcomeCase: root.replaceOutcomeCase()
        readonly property string coverFileName: {
            const path = PathUtils.pathFromAnyUrl(root.currentArtworkSource || "")
            return path.substring(path.lastIndexOf("/") + 1)
        }
        readonly property string embedOutcome:
            I18n.i18nc("@info", "Ferrous writes the new art into this album’s tracks in this folder.")

        Label {
            objectName: "replaceCoverOutcome"
            Layout.fillWidth: true
            visible: replaceCoverConfirmDialog.outcomeCase.length > 0
            wrapMode: Text.Wrap
            color: root.uiPalette.textSecondary
            textFormat: Text.PlainText
            text: replaceCoverConfirmDialog.outcomeCase === "overwrite"
                ? I18n.i18nc("@info %1 is a file name, such as cover.jpg",
                    "Ferrous overwrites %1, this folder’s cover image.", replaceCoverConfirmDialog.coverFileName)
                : (replaceCoverConfirmDialog.outcomeCase === "add"
                    ? I18n.i18nc("@info %1 is a file name, such as back.jpg",
                        "Ferrous adds a cover file beside %1, which stays.", replaceCoverConfirmDialog.coverFileName)
                    : replaceCoverConfirmDialog.embedOutcome)
        }

        // When the dialog can't tell, both cases, as conditions: a folder
        // with a JPEG or PNG gets a cover file, the one with a cover's name
        // overwritten or a new one beside the images that stay; otherwise
        // the tracks get the art. 12 px apart with the default font, more
        // with a larger one; a case's condition and outcome sit as close as
        // a question and its path.
        ColumnLayout {
            objectName: "replaceCoverConsequence"
            Layout.fillWidth: true
            visible: replaceCoverConfirmDialog.outcomeCase.length === 0
            spacing: root.uiPalette.scaledSize(Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing)

            ReplaceCoverCase {
                objectName: "replaceCoverFolderCase"
                lead: I18n.i18nc("@info", "If the folder has a JPEG or PNG image")
                outcome: I18n.i18nc("@info", "Ferrous overwrites its cover file, such as cover.jpg, or adds one "
                    + "beside its images.")
            }

            ReplaceCoverCase {
                objectName: "replaceCoverEmbedCase"
                lead: I18n.i18nc("@info", "If it has none")
                outcome: replaceCoverConfirmDialog.embedOutcome
            }
        }

        // What is lost, on its own line, whenever Replace may overwrite
        // something: a folder's cover file, or the tracks' own embedded art,
        // which embedding replaces and Ferrous keeps no copy of either. Only
        // adding a cover file loses nothing. In secondary ink, as Unsaved
        // Changes' and Quit Anyway's loss lines: under the question every
        // line is secondary (in the text's colour it outranked the outcome
        // above it), and Cancel as the default guards the overwrite.
        Label {
            objectName: "replaceCoverWarning"
            Layout.fillWidth: true
            visible: replaceCoverConfirmDialog.outcomeCase !== "add"
            wrapMode: Text.Wrap
            color: root.uiPalette.textSecondary
            textFormat: Text.PlainText
            text: I18n.i18nc("@info", "Ferrous keeps no copy of what it overwrites.")
        }

        confirmText: I18n.i18nc("@action:button", "Replace")
        // Breeze's swap: one image for the other. Its "document-replace", a
        // page with a red ×, read as Delete; red is the glyph of the
        // confirmations that delete or remove. The question and Cancel as
        // the default say that the current art is lost.
        confirmIcon: "document-swap"
        // The current album art is gone once replaced.
        destructive: true
        // The answer takes the suggestion it was asked for, at once.
        onConfirmed: {
            const index = suggestionIndex
            suggestionIndex = -1
            if (index < 0) {
                return
            }
            root.uiBridge.applyItunesArtworkSuggestion(index)
            root.finishAfterApply(index)
        }
    }
}
