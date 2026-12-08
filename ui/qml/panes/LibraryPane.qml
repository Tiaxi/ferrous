// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Shapes
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/KeyUtils.js" as KeyUtils

// The library: its region header, then the tree, on the view colour.
//
// The tree has one indent step: each level moves the chevron 16 px. An
// album row shows its thumbnail after the chevron and its year at the right
// end; a track row shows its playing or error glyph in its album's chevron
// column, its number under the album's thumbnail and its title where the
// album's name starts. A library folder's row is a folder header: its name
// semibold, right after the chevron and so left of its artists', and its
// track count at the right end. A folder glyph's slot put the name right of
// its own artists'.
//
// What is playing is amber: the playing track's row, its glyph and its
// title; a collapsed row that holds it, its name alone, with no glyph, so
// that nothing on it reads as a play button.
Rectangle {
    id: root

    required property var controller
    required property var uiBridge
    required property var libraryModel
    required property var uiPalette
    required property real snappyScrollFlickDeceleration
    required property real snappyScrollMaxFlickVelocity
    required property var stepScrollView
    required property var addLibraryFolderAction
    // The tracks the playback failed to read, from the issue history.
    property var errorController: null
    // A narrow sidebar: the header shows only the track total.
    property bool narrow: false
    // Whether the keyboard is in use, which the current row's ring shows
    // only then. Read as the pane is made, so the app follows the input
    // from the start, before the tree first has the focus.
    readonly property bool keyboardInUse: InputModality.keyboard

    // The tree's geometry: the inset of the first chevron, the indent step,
    // and the chevron, thumbnail and gaps after it. They grow with a larger
    // font, all but the inset and the chevron's gap: the indent step is the
    // chevron, and the thumbnail is 20 px with the default font, and at
    // most as large as leaves 3 px of its row above and below it, 46 px at
    // 24 pt, even, so it centres on whole pixels.
    readonly property int rowInset: 12
    readonly property int indentStep: root.chevronSize
    readonly property int chevronSize: root.uiPalette.scaledSize(16)
    // The chevron fills its column. At the default font it is Breeze's
    // 16 px arrow; at a larger one, the same arrow drawn at the column's
    // size, its stroke growing with the font as the names' stems do, about
    // 1.3 px for each 10 pt (3 px at 24 pt): Breeze draws its arrows in a
    // 1 px stroke at every size, so its 32 px arrow was a wide hairline
    // beside text of a heavier stroke, and its 22 px one, capped at that,
    // a small, light mark 34 px from the name at 24 pt, against 10 px at
    // the default font. A stroke of a pixel for each 10 pt, as the focus
    // ring's, still read as a hairline beside 3 px stems.
    readonly property bool chevronDrawn: root.uiPalette.fontScale > 1
    readonly property int chevronStroke: Math.max(1, Math.round(1.3 * root.uiPalette.fontScale))
    // The gap after the chevron's column stays 6 px: the arrow's tip is
    // 5/16 of the column in from its end, so the room from the tip to the
    // name or the cover grows with the font already, from 11 px at the
    // default font to 18 px at 24 pt. Grown with the font too, it was
    // 26 px there, a gap that read wider than the rows' rhythm.
    readonly property int chevronGap: 6
    // How far either side of its column a press still takes the chevron:
    // the room grows with the font, as the chevron does, whatever the gap.
    readonly property int chevronHitMargin: root.uiPalette.scaledSize(6)
    readonly property int thumbnailSize: 2 * Math.floor(Math.max(20,
        Math.min(root.uiPalette.scaledSize(20), root.uiPalette.rowHeight - 6)) / 2)
    readonly property int thumbnailGap: root.uiPalette.scaledSize(8)
    readonly property int thumbnailRadius: Math.max(2, Math.round(root.thumbnailSize / 10))
    // An album without a cover, or whose cover failed to load: the
    // now-playing stand-in's mark, drawn for 20 px, on a tile of the plot's
    // floor with a 1 px edge, in the thumbnail's place, so its name lines
    // up with its neighbours' and the app has one way to say "no cover"
    // (the floor's swatch alone, at about 1:1 on the view, read as a cover
    // that failed to load). At a list's size the mark is one quiet colour,
    // 5:1 on the floor: the stand-in's amber and magenta, repeated down a
    // run of albums without covers, were the tree's brightest thing, and
    // amber there is only what is playing. A cover that has not loaded yet has the hover
    // tint for the moment it takes, so that rows coming into view do not
    // flash the mark before their covers.
    readonly property color thumbnailLoadingColor: root.uiPalette.hover
    // No fill of the thumbnail's own under the tile: the loading tint,
    // wholly transparent, so that the fill changes as a cover loads, which
    // the thumbnail repaints on (Kirigami's ShadowedTexture does not for
    // its image alone under the software renderer).
    readonly property color thumbnailMissingColor: ColorUtils.withAlpha(root.thumbnailLoadingColor, 0)
    // The year, and a library folder's track count, 4 px in from the
    // text's right end, clear of the scrollbar.
    readonly property int yearInset: Kirigami.Units.smallSpacing
    readonly property int stateGlyphSize: root.uiPalette.scaledSize(12)
    // An unreadable track's mark: an error's ring with a cross, at the
    // status bar's size, in the negative colour, as the queue's. It fills
    // the chevron column it is centred in.
    readonly property string errorGlyph: Qt.resolvedUrl("../assets/status-error.svg")
    readonly property int errorGlyphSize: root.uiPalette.scaledSize(16)

    // Each library folder's track count, by its path.
    readonly property var rootTrackCounts: {
        const counts = {}
        const entries = root.uiBridge.libraryRootEntries || []
        for (let i = 0; i < entries.length; ++i) {
            const path = String(entries[i].path || "")
            if (path.length > 0) {
                counts[path] = Number(entries[i].trackCount) || 0
            }
        }
        return counts
    }

    // The playing track, and what the playback is doing with it.
    readonly property string currentTrackPath: root.uiBridge.currentTrackPath || ""
    // The path of the playing track's row: the path the library holds the
    // track under, which differs from the track's own when a link is in
    // one of them.
    readonly property string nowRowPath: (root.uiBridge.currentTrackLibraryPath || "") || root.currentTrackPath
    readonly property string playbackState: root.uiBridge.playbackState || ""
    // The keys of the rows that hold the playing track, as the backend
    // groups the tree: one artist row can gather tracks from more than one
    // folder, so the rows' paths cannot tell.
    readonly property var currentTrackTreeKeys: root.uiBridge.currentTrackTreeKeys || []

    // A track change: the rows that become now are amber at once, from
    // their own state; the track row that was now, or the collapsed rows
    // that held it, fade their amber out (#373 Motion). `nowTrack` is the
    // track that is amber, with the rows that hold it, as last seen. The
    // backend names the holding rows a moment after the track, so the
    // last names it gave are kept until the track changes.
    property var nowTrack: null
    readonly property QtObject nowFade: treeNowFade

    Components.NowFadeOut {
        id: treeNowFade
    }

    function followNowTrack() {
        const track = root.currentTrackPath
        const state = root.uiBridge.playbackState || "Stopped"
        const keys = root.uiBridge.currentTrackTreeKeys || []
        const was = root.nowTrack
        // Only another track fades the row out: the library's path for
        // the same track, found a moment later, only moves its amber.
        if (was !== null && track !== was.track) {
            root.nowFade.start(was)
        }
        root.nowTrack = state !== "Stopped" && track.length > 0
            ? {
                track: track,
                path: root.nowRowPath,
                keys: keys.length > 0 || was === null || was.track !== track ? keys : was.keys,
                glyph: state === "Paused" ? "media-playback-pause" : "media-playback-start"
            }
            : null
    }

    onCurrentTrackPathChanged: root.followNowTrack()
    onNowRowPathChanged: root.followNowTrack()
    onPlaybackStateChanged: root.followNowTrack()
    onCurrentTrackTreeKeysChanged: root.followNowTrack()
    Component.onCompleted: root.followNowTrack()

    // The track total alone, which the header shows when the whole totals
    // don't fit: in a narrow sidebar always, and at a large font in any
    // width, rather than the artists alone.
    readonly property string compactTotalsText: root.uiBridge.libraryLoaded === true
        && root.uiBridge.libraryRootCount > 0 && root.uiBridge.libraryTrackCount > 0
        ? I18n.i18ncp("@info:status library totals", "%1 track", "%1 tracks",
                      root.uiBridge.libraryTrackCount)
        : ""

    readonly property string totalsText: {
        // Nothing until the backend has read the library: its counts are
        // not known yet.
        if (root.uiBridge.libraryLoaded !== true) {
            return ""
        }
        // Without a library folder, the totals' place says so; the queue
        // has the first steps (QueuePane's firstRun).
        if (root.uiBridge.libraryRootCount === 0) {
            return I18n.i18nc("@info:status library totals, no library folder added", "No folders")
        }
        const parts = []
        if (root.uiBridge.libraryTrackCount > 0) {
            if (root.narrow) {
                parts.push(root.compactTotalsText)
            } else {
                parts.push(I18n.i18ncp("@info:status library totals", "%1 artist", "%1 artists",
                                       root.uiBridge.libraryArtistCount))
                parts.push(I18n.i18ncp("@info:status library totals", "%1 album", "%1 albums",
                                       root.uiBridge.libraryAlbumCount))
                parts.push(root.compactTotalsText)
            }
        }
        // A scan's progress is the status bar's.
        return parts.join(" · ")
    }

    color: root.uiPalette.view

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Components.RegionHeader {
            id: libraryHeader
            objectName: "libraryHeader"
            Layout.fillWidth: true
            uiPalette: root.uiPalette
            leftInset: root.rowInset
            rightInset: root.rowInset
            title: I18n.i18nc("@title library region", "Library")
            totals: root.totalsText
            compactTotals: root.compactTotalsText
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: libraryAlbumView
                objectName: "libraryView"
                // The controller pages and scrolls by it.
                readonly property real rowHeight: root.uiPalette.rowHeight
                anchors.fill: parent
                clip: true
                model: root.libraryModel
                activeFocusOnTab: true
                focus: true
                reuseItems: true
                cacheBuffer: 200
                boundsBehavior: Flickable.StopAtBounds
                boundsMovement: Flickable.StopAtBounds
                flickDeceleration: root.snappyScrollFlickDeceleration
                maximumFlickVelocity: root.snappyScrollMaxFlickVelocity
                pixelAligned: true
                Accessible.role: Accessible.Tree
                Accessible.name: I18n.i18nc("@label", "Library")

                // Expanding a row opens its children downward: they are in
                // place at once, under the rows below, which slide down and
                // uncover them; collapsing is the same played back, the
                // rows sliding up over the children, on the same duration
                // and curve. The children show only above
                // the fold, the top of the rows sliding: no child's text is
                // ever under a sliding row's, and none shows below the last
                // row either. The toggled row and the rows above it stay
                // put. Only a toggle moves: the controller sets
                // `animatesToggle` while the view lays it out, and starts
                // the fold with it, so scans, searches and restores change
                // the rows at once.
                property bool animatesToggle: false
                readonly property int toggleDuration: Kirigami.Units.longDuration
                readonly property bool togglesMove: libraryAlbumView.animatesToggle
                    && libraryAlbumView.toggleDuration > 0
                readonly property QtObject openAnimation: treeOpenAnimation
                readonly property QtObject closeAnimation: treeCloseAnimation
                readonly property QtObject foldAnimation: treeFoldAnimation
                // Where the rows below the toggled one are, in content
                // coordinates: the top of the first, as it slides.
                property real foldEdge: 0
                readonly property bool folding: treeFoldAnimation.running

                // Starts the fold of a toggle that inserted (`delta` > 0)
                // or removed rows under the row at `index`, as the view
                // starts sliding the rows below.
                function startFold(index, delta) {
                    if (!libraryAlbumView.togglesMove || index < 0 || delta === 0) {
                        return
                    }
                    const row = libraryAlbumView.itemAtIndex(index)
                    const top = (row ? row.y : index * libraryAlbumView.rowHeight) + libraryAlbumView.rowHeight
                    const span = Math.abs(delta) * libraryAlbumView.rowHeight
                    treeFoldAnimation.stop()
                    treeFoldAnimation.from = delta > 0 ? top : top + span
                    treeFoldAnimation.to = delta > 0 ? top + span : top
                    libraryAlbumView.foldEdge = treeFoldAnimation.from
                    treeFoldAnimation.start()
                }

                NumberAnimation {
                    id: treeFoldAnimation
                    objectName: "libraryFoldAnimation"
                    target: libraryAlbumView
                    property: "foldEdge"
                    duration: libraryAlbumView.toggleDuration
                    easing.type: Easing.OutCubic
                }

                add: Transition {
                    objectName: "libraryOpenAddTransition"
                    enabled: libraryAlbumView.togglesMove
                    SequentialAnimation {
                        PropertyAction { property: "folded"; value: true }
                        PauseAnimation { duration: libraryAlbumView.toggleDuration }
                        PropertyAction { property: "folded"; value: false }
                    }
                }
                addDisplaced: Transition {
                    objectName: "libraryOpenTransition"
                    enabled: libraryAlbumView.togglesMove
                    SequentialAnimation {
                        PropertyAction { property: "z"; value: 2 }
                        NumberAnimation {
                            id: treeOpenAnimation
                            objectName: "libraryOpenAnimation"
                            property: "y"
                            duration: libraryAlbumView.toggleDuration
                            easing.type: Easing.OutCubic
                        }
                        PropertyAction { property: "z"; value: 1 }
                    }
                }
                // The children stay, whole, until the rows below have
                // covered them; then the view pools them.
                remove: Transition {
                    objectName: "libraryCloseRemoveTransition"
                    enabled: libraryAlbumView.togglesMove
                    SequentialAnimation {
                        PropertyAction { property: "folded"; value: true }
                        PauseAnimation { duration: libraryAlbumView.toggleDuration }
                    }
                }
                removeDisplaced: Transition {
                    objectName: "libraryCloseTransition"
                    enabled: libraryAlbumView.togglesMove
                    SequentialAnimation {
                        PropertyAction { property: "z"; value: 2 }
                        NumberAnimation {
                            id: treeCloseAnimation
                            objectName: "libraryCloseAnimation"
                            property: "y"
                            duration: libraryAlbumView.toggleDuration
                            easing.type: Easing.OutCubic
                        }
                        PropertyAction { property: "z"; value: 1 }
                    }
                }

                // The row the keyboard is on is the view's current item,
                // which the view gives the focus within it, so Tab into the
                // library lands on that row, and a screen reader reads its
                // title and kind (its first row had the focus, wherever the
                // ring was). The controller moves and scrolls to it; the
                // view does neither of itself.
                keyNavigationEnabled: false
                highlightFollowsCurrentItem: false
                function followCurrentRow() {
                    const index = root.libraryModel.indexForSelectionKey(root.controller.currentRowKey)
                    if (libraryAlbumView.currentIndex !== index) {
                        libraryAlbumView.currentIndex = index
                    }
                }
                Connections {
                    target: root.controller
                    function onCurrentRowKeyChanged() {
                        libraryAlbumView.followCurrentRow()
                    }
                }
                // The view keeps its current item through rows that open
                // and close around it; when that row leaves, as a new tree
                // moves it, the view picks another, and the row's place
                // is found again, as it is when the row's tree arrives.
                onCurrentItemChanged: libraryAlbumView.followCurrentRow()
                onCountChanged: {
                    libraryAlbumView.followCurrentRow()
                    root.controller.giveTheKeyboardARow(true)
                }

                Component.onCompleted: {
                    root.controller.registerView(libraryAlbumView)
                    libraryAlbumView.followCurrentRow()
                }
                // The keyboard comes in: a row shows where it is.
                onActiveFocusChanged: {
                    if (libraryAlbumView.activeFocus) {
                        root.controller.ensureCurrentRow()
                    }
                }
                onContentYChanged: root.controller.scheduleLibraryViewStatePersist()

                onContentHeightChanged: {
                    if (root.controller.pendingExpandFitKey.length > 0) {
                        Qt.callLater(function() {
                            root.controller.applyPendingExpansionFit()
                        })
                    }
                }

                ScrollBar.vertical: Components.LaneScrollBar {
                    id: libraryScrollBar
                    objectName: "libraryScrollBar"
                    uiPalette: root.uiPalette
                    // Beside the divider to the queue: the thumb at rest
                    // 4 px off it, so the two don't read as a doubled rule.
                    outerGap: 2
                }
                // Where the rows' states end on the right while the
                // scrollbar shows: its lane and 2 px more, so the focus
                // ring, which the tint ends with, keeps 3 px clear of the
                // thumb at its widest, as the queue's does (at the lane,
                // 1 px off it, the two read as touching). Without it, at
                // the pane's edge. The lane's room for the thumb's gap from
                // the divider (outerGap) comes on top.
                readonly property real rowStatesEnd: libraryScrollBar.visible
                    ? libraryScrollBar.lane + libraryScrollBar.outerGap + 2 : 0
                // The row under the pointer, if any: while it shows why it
                // is unreadable, the keyboard's row does not, so the list
                // gives one reason at a time.
                readonly property Item pointedRow: {
                    // Rows that move under a resting pointer, as a change of
                    // the tree moves them, take or lose its hover.
                    libraryAlbumView.rowHoverChanges
                    return libraryPointerPosition.hovered
                        ? libraryAlbumView.itemAt(libraryPointerPosition.position.x + libraryAlbumView.contentX,
                                                  libraryPointerPosition.position.y + libraryAlbumView.contentY)
                        : null
                }
                property int rowHoverChanges: 0

                // The row whose whole title shows to the pointer, or showed
                // last: its tooltip stays made, so that it fades out as the
                // style's do, and the view makes one at a time.
                property Item titleTipRow: null

                HoverHandler {
                    id: libraryPointer
                }
                // The handler's point changes at every frame of playback,
                // with the pointer at rest (#907).
                HoverPosition {
                    id: libraryPointerPosition
                    handler: libraryPointer
                }

                // A click below the last row clears the selection, and so
                // does a right-click, as in Qt's item views; with Ctrl or
                // Shift it keeps it. The row the keyboard is on stays the
                // current one. The library's menu acts only on rows, so no
                // menu opens there.
                TapHandler {
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onTapped: {
                        const tapped = point.position
                        if (libraryAlbumView.indexAt(tapped.x + libraryAlbumView.contentX,
                                                     tapped.y + libraryAlbumView.contentY) >= 0) {
                            return
                        }
                        libraryAlbumView.forceActiveFocus()
                        root.controller.clickEmptySpace(point.modifiers)
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.NoButton
                    preventStealing: true
                    onWheel: function(wheel) {
                        root.stepScrollView(libraryAlbumView, wheel, libraryAlbumView.rowHeight, 3)
                    }
                }

                // Typing selects by type-ahead, before shortcuts of a
                // single letter, such as F, see the key; Ctrl+Enter adds the
                // selection to the queue and Shift+Enter marks it to play
                // next, before a shortcut stored for either.
                Keys.onShortcutOverride: function(event) {
                    event.accepted = KeyUtils.isTypedCharacter(event)
                        || root.controller.isQueueKey(event)
                        || root.controller.isPlayNextKey(event)
                }
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Menu
                            || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
                        libraryAlbumView.openContextMenuForSelection()
                        event.accepted = true
                        return
                    }
                    root.controller.handleKeyPress(event)
                }

                // Opens the context menu from the keyboard, for the selected row.
                function openContextMenuForSelection() {
                    const index = root.controller.currentSelectionIndex()
                    if (index < 0) {
                        return
                    }
                    libraryAlbumView.positionViewAtIndex(index, ListView.Contain)
                    const row = libraryAlbumView.itemAtIndex(index)
                    if (row) {
                        row.openContextMenu(0, row.height)
                    }
                }

                delegate: Item {
                    id: libraryRow
                    objectName: "libraryRow"

                    readonly property string rowTypeResolved: rowType || ""
                    readonly property bool isAlbumRow: rowTypeResolved === "album"
                    readonly property bool isSectionRow: rowTypeResolved === "section"
                    readonly property bool isTrackRow: rowTypeResolved === "track"
                    readonly property bool isRootRow: rowTypeResolved === "root"
                    readonly property bool hasChildren: !isTrackRow && (count || 0) > 0
                    readonly property bool isExpanded: !!expanded
                    readonly property string selectionKeyResolved: selectionKey || ""
                    readonly property string artistResolved: artist || ""
                    readonly property string nameResolved: name || ""
                    readonly property string trackPathResolved: trackPath || ""
                    readonly property string openPathResolved: openPath || ""
                    readonly property var playPathsResolved: playPaths || []
                    readonly property int yearResolved: year || 0
                    readonly property int trackNumberResolved: trackNumber || 0
                    readonly property bool draggableLibraryItem: isTrackRow
                        || rowTypeResolved === "album"
                        || rowTypeResolved === "artist"
                        || playPathsResolved.length > 0
                    // An artist row shows the artist's name; its title also
                    // counts the albums.
                    readonly property string rowTitle: rowTypeResolved === "artist" && artistResolved.length > 0
                        ? artistResolved
                        : (title || name || artist || "")
                    readonly property bool showsThumbnail: isAlbumRow
                        || (isSectionRow && (coverPath || "") !== "")
                    // A library folder's tracks, which its header counts.
                    readonly property int rootTrackCount: isRootRow
                        ? (root.rootTrackCounts[openPathResolved] || 0) : 0
                    readonly property bool albumCoverInViewport: showsThumbnail
                        && (y + height >= libraryAlbumView.contentY - 48)
                        && (y <= libraryAlbumView.contentY + libraryAlbumView.height + 48)
                    readonly property int sourceIndexResolved: sourceIndex !== undefined ? sourceIndex : -1
                    readonly property int depthResolved: depth !== undefined ? depth : 0
                    // The model's role, so a row costs the same with any
                    // number of rows selected.
                    readonly property bool rowSelected: !!model.selected
                    // A track's state mark, an unreadable name and the
                    // chevron: stepped up on a selected row, over its
                    // figures, as the queue's.
                    readonly property color secondaryTextColor: rowSelected
                        ? root.uiPalette.textSecondarySelected
                        : root.uiPalette.textSecondary
                    // The amber of what plays, made readable on the
                    // selection as well, as the queue's.
                    readonly property color nowColor: rowSelected
                        ? root.uiPalette.nowSelected
                        : root.uiPalette.now
                    // The row the keyboard is on, in a list with focus,
                    // while the keyboard is in use: a click selects with the
                    // tint alone.
                    readonly property bool rowCurrent: libraryAlbumView.activeFocus
                        && root.keyboardInUse
                        && selectionKeyResolved.length > 0
                        && selectionKeyResolved === root.controller.currentRowKey
                    // Ringed: the keyboard's row, and while the queue is
                    // empty, whose hint says to press Enter to play the
                    // library's selection, the row Enter plays, from the
                    // launch, as the library has the keyboard (nothing
                    // showed which row it was). Its reason's tooltip stays
                    // the keyboard's.
                    readonly property bool rowRinged: libraryAlbumView.activeFocus
                        && (root.keyboardInUse || root.uiBridge.queueLength === 0)
                        && selectionKeyResolved.length > 0
                        && selectionKeyResolved === root.controller.currentRowKey
                    readonly property string rowKindText: isTrackRow
                        ? I18n.i18nc("@info library row kind", "Track")
                        : (isAlbumRow
                            ? I18n.i18nc("@info library row kind", "Album")
                            : (rowTypeResolved === "artist"
                                ? I18n.i18nc("@info library row kind", "Artist")
                                : (rowTypeResolved === "root"
                                    ? I18n.i18nc("@info library row kind", "Library folder")
                                    : "")))

                    // The playing track's row: what the playback does with it.
                    readonly property bool isCurrentTrack: isTrackRow
                        && root.nowRowPath.length > 0
                        && trackPathResolved === root.nowRowPath
                    readonly property bool isNow: isCurrentTrack && root.playbackState !== "Stopped"
                    readonly property string unreadableReason: isTrackRow && root.errorController
                        ? (root.errorController.unreadablePaths[trackPathResolved] || "")
                        : ""
                    // Why the track is unreadable shows for the pointer
                    // anywhere on the row, unless it holds the row down,
                    // and for the keyboard on it, unless the pointer shows
                    // another row's, as the queue's.
                    readonly property bool reasonPointed: unreadableReason.length > 0
                        && libraryRowMouseArea.containsMouse
                        && libraryRowMouseArea.pressedButtons === Qt.NoButton
                    // The keyboard's row gives way to the pointer's
                    // tooltip, its reason's or its title's, so the list
                    // shows one at a time.
                    readonly property bool reasonShown: reasonPointed
                        || (unreadableReason.length > 0 && rowCurrent
                            && !(libraryAlbumView.pointedRow !== null && libraryAlbumView.pointedRow !== libraryRow
                                 && (libraryAlbumView.pointedRow.reasonPointed
                                     || libraryAlbumView.pointedRow.titlePointed)))
                    // A title cut short shows whole for the pointer anywhere
                    // on the row, unless it holds the row down, in the
                    // reason's tooltip, at its place; an unreadable row's
                    // reason takes its place.
                    readonly property bool titleElided: rowTitleText.truncated
                    readonly property bool titlePointed: titleElided
                        && unreadableReason.length === 0
                        && libraryRowMouseArea.containsMouse
                        && libraryRowMouseArea.pressedButtons === Qt.NoButton
                    onTitlePointedChanged: {
                        if (titlePointed) {
                            libraryAlbumView.titleTipRow = libraryRow
                        }
                    }
                    // A collapsed row that holds the playing track: its
                    // name is amber, quieter while the playback is paused.
                    readonly property bool holdsNow: hasChildren && !isExpanded
                        && root.playbackState !== "Stopped"
                        && root.currentTrackTreeKeys.indexOf(key || "") >= 0
                    // The amber left on the track row that was now, or on
                    // a collapsed row that held it, fading out after a
                    // track change; 0 on every other row.
                    readonly property real amberLeft: {
                        const fading = treeNowFade.target
                        if (fading === null) {
                            return 0
                        }
                        if (isTrackRow) {
                            return !isNow && trackPathResolved === fading.path ? treeNowFade.level : 0
                        }
                        return hasChildren && !isExpanded && !holdsNow
                            && fading.keys.indexOf(key || "") >= 0
                            ? treeNowFade.level : 0
                    }
                    // As the queue's: an unreadable file's error mark before
                    // the stop mark of a track that failed to play.
                    readonly property bool showsError: !isNow && unreadableReason.length > 0
                    readonly property string stateGlyph: {
                        if (isNow) {
                            return root.playbackState === "Paused"
                                ? "media-playback-pause" : "media-playback-start"
                        }
                        if (showsError) {
                            return root.errorGlyph
                        }
                        return isCurrentTrack ? "media-playback-stop" : ""
                    }

                    // Where the chevron of this row's level is; a track's
                    // glyph is in its parent's.
                    readonly property real chevronX: root.rowInset + root.indentStep * depthResolved
                    // A row's state glyph is in the chevron column of the
                    // level above: where a track's album has its chevron,
                    // and left of a collapsed album's or artist's own.
                    readonly property real stateX: Math.max(0, chevronX - root.indentStep)
                    // The right end of the row's text: clear of the
                    // scrollbar lane, and the inset.
                    readonly property real textEnd: width - Kirigami.Units.largeSpacing - root.rowInset
                    readonly property real titleX: isTrackRow
                        ? stateX + root.chevronSize + root.chevronGap + root.thumbnailSize + root.thumbnailGap
                        : chevronX + root.chevronSize + root.chevronGap
                            + (showsThumbnail ? root.thumbnailSize + root.thumbnailGap : 0)

                    function actionRowMap() {
                        return {
                            selectionKey: selectionKeyResolved,
                            sourceIndex: sourceIndexResolved,
                            rowType: rowTypeResolved,
                            artist: artist || "",
                            name: name || "",
                            title: rowTitle,
                            trackPath: trackPathResolved,
                            openPath: openPathResolved,
                            playPaths: playPathsResolved
                        }
                    }

                    function openContextMenu(x, y) {
                        libraryContextMenu.rowMap = libraryRow.actionRowMap()
                        libraryContextMenu.popupAt(libraryRow, x, y)
                    }

                    width: ListView.view.width
                    height: libraryAlbumView.rowHeight
                    // The rows below a toggled row over its children; see
                    // the view's transitions.
                    z: 1
                    // A child of a toggled row, shown only above the fold
                    // while its transition runs, and until the view pools it.
                    property bool folded: false
                    readonly property real shownHeight: folded
                        ? Math.max(0, Math.min(height, libraryAlbumView.foldEdge - y))
                        : height

                    // A pooled row comes back plain, whatever transition
                    // it left in.
                    ListView.onReused: {
                        libraryRow.z = 1
                        libraryRow.folded = false
                        libraryRow.visible = true
                    }
                    // A pooled row is hidden by the row itself: Qt leaves
                    // one drawn where it was when the view marked it to
                    // move before pooling it, as it does for the rows of a
                    // later removed run, such as a second library folder's
                    // under Collapse All (the view has transitions, so it
                    // marks them even while they are off).
                    ListView.onPooled: {
                        libraryRow.visible = false
                        if (libraryAlbumView.titleTipRow === libraryRow) {
                            libraryAlbumView.titleTipRow = null
                        }
                    }

                    Accessible.role: Accessible.TreeItem
                    Accessible.name: rowTitle
                    // A row takes the keyboard's focus, as the tree's
                    // current row, as every other stop says it can.
                    Accessible.focusable: true
                    // QML cannot set the expanded state, so the description
                    // tells it, why an unreadable track is marked, and, for
                    // a collapsed row whose name is amber, that it holds the
                    // playing or the paused track.
                    Accessible.description: hasChildren
                        ? (isExpanded
                            ? I18n.i18nc("@info %1 is a library row kind", "%1, expanded", rowKindText)
                            : (!holdsNow
                                ? I18n.i18nc("@info %1 is a library row kind", "%1, collapsed", rowKindText)
                                : (root.playbackState === "Paused"
                                    ? I18n.i18nc("@info %1 is a library row kind",
                                                 "%1, collapsed, contains the paused track", rowKindText)
                                    : I18n.i18nc("@info %1 is a library row kind",
                                                 "%1, collapsed, contains the playing track", rowKindText))))
                        : (unreadableReason.length > 0
                            ? I18n.i18nc("@info %1 is a library row kind, %2 why its file cannot be read",
                                         "%1, %2", rowKindText, unreadableReason)
                            : rowKindText)
                    Accessible.selectable: true
                    Accessible.selected: rowSelected

                    // The row as drawn, cut at the fold.
                    Item {
                        objectName: "libraryRowClip"
                        width: libraryRow.width
                        height: libraryRow.shownHeight
                        clip: libraryRow.shownHeight < libraryRow.height
                        visible: libraryRow.shownHeight > 0

                        Item {
                            objectName: "libraryRowContent"
                            width: libraryRow.width
                            height: libraryRow.height

                            Components.RowBackground {
                                uiPalette: root.uiPalette
                                opaque: true
                                hovered: libraryRowMouseArea.containsMouse
                                hoverColor: root.uiPalette.rowHover
                                selected: libraryRow.rowSelected
                                // A selected row answers the pointer too,
                                // as the queue's.
                                selectedHover: true
                                // A rule between library folders, in the
                                // seam where two regions meet: in the
                                // header's hairline it was a faint line
                                // (about 1.2:1 dark) that read as no break.
                                topRule: libraryRow.isRootRow && index > 0
                                topRuleColor: root.uiPalette.seam
                                active: libraryAlbumView.activeFocus
                                focused: libraryRow.rowRinged
                                // Every state ends clear of the scrollbar's
                                // lane while it shows, and of its thumb.
                                scrollbarLane: libraryAlbumView.rowStatesEnd
                            }

                            Item {
                                id: expanderIcon
                                objectName: "libraryRowChevron"
                                // Breeze's arrow's name, which the drawn
                                // one points as.
                                readonly property string source: !libraryRow.hasChildren
                                    ? ""
                                    : (libraryRow.isExpanded
                                        ? "arrow-down"
                                        : (Qt.application.layoutDirection === Qt.RightToLeft
                                            ? "arrow-left" : "arrow-right"))
                                // Stepped up on a selected row, with its
                                // other secondary marks.
                                readonly property color color: libraryRow.secondaryTextColor
                                visible: libraryRow.hasChildren
                                x: libraryRow.chevronX
                                y: Math.round((libraryRow.height - height) / 2)
                                width: root.chevronSize
                                height: root.chevronSize

                                Kirigami.Icon {
                                    objectName: "libraryRowChevronIcon"
                                    anchors.fill: parent
                                    visible: !root.chevronDrawn
                                    source: root.chevronDrawn ? "" : expanderIcon.source
                                    isMask: true
                                    color: expanderIcon.color
                                }

                                // Breeze's 16 px arrow-right at the column's
                                // size: its stroke's middle from (5.35,
                                // 2.35) to the tip at (11, 8) and back to
                                // (5.35, 13.65), turned to point down or
                                // left as Breeze's other arrows are. Made
                                // only where it shows.
                                Loader {
                                    anchors.fill: parent
                                    active: root.chevronDrawn && libraryRow.hasChildren

                                    sourceComponent: Shape {
                                        id: drawnChevron
                                        objectName: "libraryRowChevronDrawn"
                                        readonly property real unit: width / 16
                                        rotation: expanderIcon.source === "arrow-down" ? 90
                                            : expanderIcon.source === "arrow-left" ? 180 : 0
                                        preferredRendererType: Shape.CurveRenderer
                                        antialiasing: true

                                        ShapePath {
                                            objectName: "libraryRowChevronStroke"
                                            strokeColor: expanderIcon.color
                                            strokeWidth: root.chevronStroke
                                            fillColor: "transparent"
                                            capStyle: ShapePath.FlatCap
                                            joinStyle: ShapePath.MiterJoin
                                            startX: 5.35 * drawnChevron.unit
                                            startY: 2.35 * drawnChevron.unit
                                            PathLine { x: 11 * drawnChevron.unit; y: 8 * drawnChevron.unit }
                                            PathLine { x: 5.35 * drawnChevron.unit; y: 13.65 * drawnChevron.unit }
                                        }
                                    }
                                }
                            }

                            // A track's state: playing, paused or stopped, or
                            // unreadable.
                            Kirigami.Icon {
                                objectName: "libraryRowState"
                                readonly property string glyph: libraryRow.stateGlyph
                                visible: glyph.length > 0
                                x: Math.round(libraryRow.stateX + (root.chevronSize - width) / 2)
                                y: Math.round((libraryRow.height - height) / 2)
                                width: libraryRow.showsError ? root.errorGlyphSize : root.stateGlyphSize
                                height: width
                                // At its size, which grows with the font.
                                roundToIconSize: false
                                source: glyph
                                isMask: true
                                color: libraryRow.isNow
                                    ? libraryRow.nowColor
                                    : !libraryRow.showsError ? libraryRow.secondaryTextColor
                                    : libraryRow.rowSelected ? root.uiPalette.negativeSelected
                                    : root.uiPalette.negative
                            }

                            // Why an unreadable track is marked
                            // (reasonShown), from its name, below the row
                            // unless near the view's bottom, and clear of
                            // the playing row, as the queue's: on the 16 px
                            // glyph alone, the pointer had to find it, and
                            // the keyboard never could. Only such a row
                            // makes one, and a row whose title is cut short,
                            // for its whole title (titlePointed), from the
                            // pointer's coming until another row's comes.
                            Loader {
                                id: rowToolTipLoader
                                active: libraryRow.unreadableReason.length > 0
                                    || (libraryRow.titleElided && libraryAlbumView.titleTipRow === libraryRow)
                                sourceComponent: Components.RowReasonToolTip {
                                    objectName: libraryRow.unreadableReason.length > 0
                                        ? "libraryRowReason" : "libraryRowTitleToolTip"
                                    row: libraryRow
                                    x: libraryRow.titleX
                                    rowTop: libraryRow.y - libraryAlbumView.contentY
                                    viewHeight: libraryAlbumView.height
                                    room: libraryRow.width - libraryAlbumView.rowStatesEnd - libraryRow.titleX
                                        - Kirigami.Units.smallSpacing
                                    // The rows are alike in height: the
                                    // rows it would cover follow from its
                                    // index. The playing track's, or the
                                    // collapsed row that holds it.
                                    coversNow: function(top, bottom) {
                                        const rowHeight = libraryAlbumView.rowHeight
                                        const first = Math.floor(top / rowHeight)
                                        const last = Math.ceil(bottom / rowHeight) - 1
                                        for (let step = first; step <= last; ++step) {
                                            const other = step !== 0 ? libraryAlbumView.itemAtIndex(index + step) : null
                                            if (other !== null && (other.isNow || other.holdsNow)) {
                                                return true
                                            }
                                        }
                                        return false
                                    }
                                    // Once it is made, so that it waits
                                    // the style's delay, which it has then.
                                    visible: rowToolTipLoader.status === Loader.Ready
                                        && (libraryRow.reasonShown || libraryRow.titlePointed)
                                    message: libraryRow.unreadableReason.length > 0
                                        ? libraryRow.unreadableReason
                                        : libraryRow.rowTitle
                                }
                            }

                            // The glyph a track row had while it was now, fading
                            // out over whatever it shows next.
                            Kirigami.Icon {
                                objectName: "libraryRowFadingState"
                                visible: libraryRow.isTrackRow && libraryRow.amberLeft > 0
                                x: Math.round(libraryRow.stateX + (root.chevronSize - width) / 2)
                                y: Math.round((libraryRow.height - height) / 2)
                                width: root.stateGlyphSize
                                height: root.stateGlyphSize
                                source: visible ? treeNowFade.target.glyph : ""
                                isMask: true
                                color: libraryRow.nowColor
                                opacity: libraryRow.amberLeft
                            }

                            Kirigami.ShadowedImage {
                                id: rowThumbnail
                                objectName: "libraryRowThumbnail"
                                // No cover to show: none, or one that failed.
                                readonly property bool missing: status !== Image.Ready
                                    && ((coverPath || "") === "" || status === Image.Error)
                                visible: libraryRow.showsThumbnail
                                x: libraryRow.chevronX + root.chevronSize + root.chevronGap
                                y: Math.round((libraryRow.height - height) / 2)
                                width: root.thumbnailSize
                                height: root.thumbnailSize
                                radius: root.thumbnailRadius
                                color: status === Image.Ready ? "transparent"
                                    : (rowThumbnail.missing ? root.thumbnailMissingColor
                                                            : root.thumbnailLoadingColor)
                                source: libraryRow.albumCoverInViewport
                                    ? root.uiBridge.libraryThumbnailSource(coverPath || "", coverStamp || "")
                                    : ""
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                sourceSize.width: Math.ceil(root.thumbnailSize * Screen.devicePixelRatio)
                                sourceSize.height: Math.ceil(root.thumbnailSize * Screen.devicePixelRatio)
                            }

                            // An album without a cover: the no-art tile in
                            // the thumbnail's place.
                            Components.NoCoverTile {
                                objectName: "libraryRowCoverPlaceholder"
                                uiPalette: root.uiPalette
                                size: root.thumbnailSize
                                visible: libraryRow.showsThumbnail && rowThumbnail.missing
                                x: rowThumbnail.x
                                y: rowThumbnail.y
                                radius: rowThumbnail.radius
                            }

                            Text {
                                objectName: "libraryRowNumber"
                                visible: libraryRow.isTrackRow && libraryRow.trackNumberResolved > 0
                                x: libraryRow.stateX + root.chevronSize + root.chevronGap
                                width: root.thumbnailSize
                                height: libraryRow.height
                                verticalAlignment: Text.AlignVCenter
                                horizontalAlignment: Text.AlignRight
                                textFormat: Text.PlainText
                                text: libraryRow.trackNumberResolved > 0 ? String(libraryRow.trackNumberResolved) : ""
                                font.family: root.uiPalette.baseFont.family
                                font.pointSize: root.uiPalette.basePointSize
                                font.features: root.uiPalette.tabularFigures
                                color: root.uiPalette.textTertiaryOn(libraryRow.rowSelected,
                                    libraryRowMouseArea.containsMouse)
                            }

                            Text {
                                id: rowTitleText
                                objectName: "libraryRowTitle"
                                x: libraryRow.titleX
                                // Up to the year or the track count, or the
                                // text's end.
                                width: Math.max(0, yearText.x - x - (yearText.shown ? root.thumbnailGap : 0))
                                height: libraryRow.height
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                                text: libraryRow.rowTitle
                                font.family: root.uiPalette.baseFont.family
                                font.pointSize: root.uiPalette.basePointSize
                                // A library folder's name heads its rows, as the
                                // search palette's group headings head theirs:
                                // semibold, in the secondary ink, a step under the
                                // region's "Library" heading above it in the text's
                                // (in the text's ink, at medium, it read almost as
                                // an artist's row, and in it at semibold it stacked
                                // against the heading at one weight).
                                readonly property color plainColor: libraryRow.unreadableReason.length > 0
                                    || libraryRow.isRootRow
                                    ? libraryRow.secondaryTextColor
                                    : root.uiPalette.text
                                // The title's share of amber, which sets its weight
                                // and its colour together, so the two change in the
                                // same frame: semibold while it is mostly amber.
                                readonly property real amber: libraryRow.isNow || libraryRow.holdsNow
                                    ? 1 : libraryRow.amberLeft
                                // The amber of a collapsed row that holds the
                                // playing track while it is paused: quieter, yet
                                // still 4.5:1 on the row (UiPalette.nowPausedOpacity,
                                // nowSelectedPausedOpacity).
                                readonly property color nowColor: libraryRow.holdsNow && root.playbackState === "Paused"
                                    ? ColorUtils.withAlpha(libraryRow.nowColor, libraryRow.rowSelected
                                        ? root.uiPalette.nowSelectedPausedOpacity
                                        : root.uiPalette.nowPausedOpacity)
                                    : libraryRow.nowColor
                                font.weight: amber >= 0.5 || libraryRow.isRootRow ? Font.DemiBold : Font.Normal
                                color: amber >= 1
                                    ? nowColor
                                    : (amber > 0 ? ColorUtils.mixColor(plainColor, nowColor, amber) : plainColor)
                            }

                            // An album's year, or a library folder's track count.
                            Text {
                                id: yearText
                                objectName: libraryRow.isRootRow ? "libraryRowCount" : "libraryRowYear"
                                // From the row's data, not from `visible`, which
                                // also follows the row's own visibility. A row
                                // without a year has no text, so its width is 0
                                // and the title reaches the right end.
                                readonly property bool shown: libraryRow.isRootRow
                                    ? libraryRow.rootTrackCount > 0
                                    : libraryRow.yearResolved > 0 && !libraryRow.isTrackRow
                                visible: shown
                                // At the text's right end. The width is the
                                // implicit one: binding it again relays out the
                                // text, whose implicit width the binding reads
                                // (#474).
                                x: libraryRow.textEnd - root.yearInset - implicitWidth
                                height: libraryRow.height
                                verticalAlignment: Text.AlignVCenter
                                textFormat: Text.PlainText
                                text: !shown
                                    ? ""
                                    : (libraryRow.isRootRow
                                        ? I18n.i18ncp("@info library folder's track count", "%1 track", "%1 tracks",
                                                      libraryRow.rootTrackCount)
                                        : String(libraryRow.yearResolved))
                                font.family: root.uiPalette.baseFont.family
                                font.pointSize: root.uiPalette.smallPointSize
                                font.features: root.uiPalette.tabularFigures
                                color: root.uiPalette.textTertiaryOn(libraryRow.rowSelected,
                                    libraryRowMouseArea.containsMouse)
                            }
                        }
                    }

                    Drag.active: libraryRowMouseArea.drag.active && draggableLibraryItem
                    Drag.source: libraryRow
                    Drag.hotSpot.x: 16
                    Drag.hotSpot.y: height * 0.5
                    Drag.dragType: Drag.Automatic
                    Drag.supportedActions: Qt.CopyAction

                    Item {
                        id: libraryDragProxy
                        visible: false
                    }

                    MouseArea {
                        id: libraryRowMouseArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onContainsMouseChanged: libraryAlbumView.rowHoverChanges++
                        preventStealing: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        drag.target: draggableLibraryItem ? libraryDragProxy : null
                        drag.smoothed: false

                        // Whether a press at `x` is on the chevron.
                        function onChevron(x) {
                            return libraryRow.hasChildren
                                && x >= libraryRow.chevronX - root.chevronHitMargin
                                && x <= libraryRow.chevronX + root.chevronSize + root.chevronHitMargin
                        }

                        onReleased: {
                            libraryDragProxy.x = 0
                            libraryDragProxy.y = 0
                        }

                        onClicked: function(mouse) {
                            libraryAlbumView.forceActiveFocus()
                            const rowMap = libraryRow.actionRowMap()
                            if (mouse.button === Qt.LeftButton && onChevron(mouse.x)) {
                                root.controller.focusRow(libraryRow.selectionKeyResolved)
                                root.controller.toggleNode(key)
                                return
                            }
                            root.controller.handleRowSelection(
                                index,
                                rowMap,
                                mouse.button,
                                mouse.modifiers || Qt.NoModifier)
                            if (mouse.button === Qt.RightButton) {
                                libraryRow.openContextMenu(mouse.x, mouse.y)
                            }
                        }

                        onDoubleClicked: function(mouse) {
                            const rowMap = libraryRow.actionRowMap()
                            if (onChevron(mouse.x)) {
                                root.controller.toggleNode(key)
                                return
                            }
                            root.controller.playRowItems(rowMap)
                        }
                    }
                }

                // One menu for every row, rather than one in each row. Its
                // first items name what they act on: the row, or every
                // selected row when it is one of several.
                Components.AppMenu {
                    id: libraryContextMenu
                    objectName: "libraryContextMenu"
                    property var rowMap: ({})
                    readonly property string rowType: libraryContextMenu.rowMap.rowType || ""
                    readonly property bool actsOnSelection: root.controller.selectionCount() > 1
                        && root.libraryModel.isKeySelected(libraryContextMenu.rowMap.selectionKey || "")

                    Components.KeyHintMenuItem {
                        objectName: "libraryPlayItem"
                        text: {
                            if (libraryContextMenu.actsOnSelection) {
                                return I18n.i18nc("@action:inmenu", "Play Selection")
                            }
                            switch (libraryContextMenu.rowType) {
                            case "artist":
                                return I18n.i18nc("@action:inmenu", "Play Artist")
                            case "album":
                                return I18n.i18nc("@action:inmenu", "Play Album")
                            case "track":
                                return I18n.i18nc("@action:inmenu", "Play Track")
                            // A library folder's row, or an album's
                            // subfolder's.
                            case "root":
                            case "section":
                                return I18n.i18nc("@action:inmenu", "Play Folder")
                            default:
                                return I18n.i18nc("@action:inmenu", "Play")
                            }
                        }
                        icon.name: "media-playback-start"
                        // What Enter does in the library.
                        keyHint: I18n.i18nc("@info:shortcut key name", "Enter")
                        enabled: root.controller.isActionableRow(libraryContextMenu.rowMap)
                        onTriggered: root.controller.playRowItems(libraryContextMenu.rowMap)
                    }

                    Components.KeyHintMenuItem {
                        objectName: "libraryQueueItem"
                        text: {
                            if (libraryContextMenu.actsOnSelection) {
                                return I18n.i18nc("@action:inmenu", "Add Selection to Queue")
                            }
                            switch (libraryContextMenu.rowType) {
                            case "artist":
                                return I18n.i18nc("@action:inmenu", "Add Artist to Queue")
                            case "album":
                                return I18n.i18nc("@action:inmenu", "Add Album to Queue")
                            case "track":
                                return I18n.i18nc("@action:inmenu", "Add Track to Queue")
                            case "root":
                            case "section":
                                return I18n.i18nc("@action:inmenu", "Add Folder to Queue")
                            default:
                                return I18n.i18nc("@action:inmenu", "Add to Queue")
                            }
                        }
                        icon.name: "media-playlist-append"
                        // What Ctrl+Enter does in the library.
                        keyHint: I18n.i18nc("@info:shortcut key name", "Ctrl+Enter")
                        enabled: root.controller.isActionableRow(libraryContextMenu.rowMap)
                        onTriggered: root.controller.appendRowItems(libraryContextMenu.rowMap)
                    }

                    Components.KeyHintMenuItem {
                        objectName: "libraryPlayNextItem"
                        text: I18n.i18nc("@action:inmenu", "Play Next")
                        // Breeze's "add next" to a list, the pair of Add to
                        // Queue's "add at the end", as in the queue's menu.
                        icon.name: "media-playlist-append-next"
                        // What Shift+Enter does in the library.
                        keyHint: I18n.i18nc("@info:shortcut key name", "Shift+Enter")
                        enabled: root.controller.isActionableRow(libraryContextMenu.rowMap)
                        onTriggered: root.controller.playNextRowItems(libraryContextMenu.rowMap)
                    }

                    MenuSeparator {}

                    // A track's folder shows with the track selected; a
                    // library folder's, an artist's, an album's or a
                    // subfolder's is the folder itself, which is not the
                    // one that contains it.
                    Components.AppMenuItem {
                        objectName: "libraryOpenFolderItem"
                        text: libraryContextMenu.rowType === "track"
                            ? I18n.i18nc("@action:inmenu", "Open Containing Folder")
                            : I18n.i18nc("@action:inmenu", "Open Folder")
                        icon.name: "folder-open"
                        enabled: libraryContextMenu.rowType === "track"
                            ? (libraryContextMenu.rowMap.trackPath || "").length > 0
                            : (libraryContextMenu.rowMap.openPath || "").length > 0
                        onTriggered: {
                            if (libraryContextMenu.rowType === "track") {
                                root.uiBridge.openContainingFolder(libraryContextMenu.rowMap.trackPath || "")
                            } else {
                                root.uiBridge.openInFileBrowser(libraryContextMenu.rowMap.openPath || "")
                            }
                        }
                    }

                    Components.AppMenuItem {
                        objectName: "libraryEditTagsItem"
                        text: I18n.i18nc("@action:inmenu", "Edit Tags…")
                        icon.name: "document-edit"
                        visible: root.controller.canOpenTagEditorForRow(libraryContextMenu.rowMap)
                        enabled: root.controller.canOpenTagEditorForRow(libraryContextMenu.rowMap)
                        onTriggered: root.controller.openTagEditorForRow(libraryContextMenu.rowMap)
                    }

                    // With the row's other commands, after its folder and
                    // tags: of the row, or of every selected row when it
                    // is one of several.
                    Components.AppMenuItem {
                        objectName: "libraryPropertiesItem"
                        text: I18n.i18nc("@action:inmenu", "Properties")
                        icon.name: "document-properties"
                        enabled: root.controller.canShowPropertiesForRow(libraryContextMenu.rowMap)
                        onTriggered: root.controller.showPropertiesForRow(libraryContextMenu.rowMap)
                    }

                    MenuSeparator {}

                    // The header has no buttons: collapsing the whole tree
                    // is here, last, after the row's own commands, as it
                    // acts on the tree and not on the row (alone between
                    // two separators, it split the row's commands from
                    // Properties).
                    Components.AppMenuItem {
                        objectName: "libraryCollapseAllItem"
                        text: I18n.i18nc("@action:inmenu", "Collapse All")
                        icon.name: "collapse-all"
                        // Only while a row shows expanded.
                        enabled: root.libraryModel.hasExpandedRows
                        onTriggered: root.controller.collapseAll()
                    }
                }
            }

            // With library folders but no tracks yet: one quiet line where
            // the first row would be. Without folders the library shows
            // only its header; the queue explains the first steps.
            Text {
                id: libraryEmptyState
                objectName: "libraryEmptyStateLabel"
                readonly property bool loading: root.controller.isTreeLoading()
                visible: root.uiBridge.libraryRootCount > 0
                    && libraryAlbumView.count === 0
                    && !root.uiBridge.libraryScanInProgress
                x: root.rowInset
                width: Math.max(0, parent.width - 2 * root.rowInset)
                height: root.uiPalette.rowHeight
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                textFormat: Text.PlainText
                text: libraryEmptyState.loading
                    ? I18n.i18nc("@info", "Loading library…")
                    : I18n.i18nc("@info", "No music found in the library folders")
                font: root.uiPalette.baseFont
                color: root.uiPalette.textSecondary
            }
        }
    }
}
