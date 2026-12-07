// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Shapes
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/KeyUtils.js" as KeyUtils

Rectangle {
    id: root

    required property var controller
    required property var uiBridge
    required property var uiPalette
    required property real preferredHeight
    required property int playlistIndicatorColumnWidth
    required property int playlistOrderColumnWidth
    required property var playlistOrderText
    required property var libraryController
    required property var stepScrollView
    // The keys of the window's Move Up and Move Down, which the context
    // menu shows beside its own.
    property string moveUpKeyHint: ""
    property string moveDownKeyHint: ""
    required property real snappyScrollFlickDeceleration
    required property real snappyScrollMaxFlickVelocity
    required property var droppedExternalPaths
    // The tracks the playback failed to read, from the issue history.
    property var errorController: null
    // What the first-run message's button does.
    property var addLibraryFolderAction: null
    // Whether the keyboard is in use, which the current row's ring shows
    // only then. Read as the pane is made, so the app follows the input
    // from the start, before the queue first has the focus.
    readonly property bool keyboardInUse: InputModality.keyboard
    // The widest the queue's minimum width gets while the title alone fits
    // in it: what the narrowest window the design is drawn for, 1000 px,
    // leaves the queue. A larger font drops Artist there rather than push
    // the window wider than the screen.
    property real minimumWidthLimit: Infinity

    // The columns, which the header and the rows share: the state glyph,
    // the number, then Title, Artist, Album and Length. Text that does not
    // fit its column is elided, so it never runs into the next. Length has
    // its room first, as wide as its longest value and a little more; of
    // the room left for the text, the title takes what the others leave,
    // a little under half by default, with Artist a little over a quarter
    // and Album a little less, as album names run shorter. Artist, Album
    // and Length have
    // the widths the user dragged their handles to, which the settings
    // keep, or those defaults. A column's width is that of its text; the
    // gaps between the columns come on top. Sizes are those of the design
    // at the default font, and grow with it as the rows do.
    readonly property real sizeScale: root.uiPalette.rowHeight / 26
    // An unreadable row's mark: an error's ring with a cross, at the
    // status bar's size, in the negative colour, as the status bar and
    // Recent Issues mark the same failure; the triangle means a warning
    // everywhere (the row had it, in red, for an error).
    readonly property string errorGlyph: Qt.resolvedUrl("../assets/status-error.svg")
    readonly property int errorGlyphSize: root.uiPalette.scaledSize(16)
    // Between the number and the title, and between the other columns.
    // Less the room the header's summary claims from them (see
    // summaryClaim).
    readonly property real titleGap: root.unclaimedTitleGap - root.titleGapClaim
    readonly property real columnGap: root.unclaimedColumnGap - root.columnGapClaim
    readonly property real unclaimedTitleGap: root.compactColumns ? root.compactGap : root.standardTitleGap
    readonly property real unclaimedColumnGap: root.compactColumns ? root.handleGutter : root.standardColumnGap
    readonly property real standardTitleGap: Math.round(12 * root.sizeScale)
    // A gap before a column that has a resize handle holds the handle's
    // focus frame clear of the column's label and of the column before it
    // (handleClearance), so the columns stay put when focus arrives
    // (handleGutter).
    readonly property real standardColumnGap: Math.max(Math.round(16 * root.sizeScale),
                                                       root.resizeFrameWidth + 2 * root.standardHandleClearance)

    // The focus ring's stroke: 1 px, 2 px from a 15 pt font up, as the
    // rows' ring (RowBackground).
    readonly property int ringWidth: Math.max(1, Math.round(root.uiPalette.fontScale))
    // A focused resize handle: its resize mark, the shape of the pointer
    // over a divider, a short bar in the focus ring's colour with a filled
    // arrowhead on either side of it across a 1 px gap, "◂|▸", in a frame
    // of the rows' focus ring, 1 px clear of the mark, both centred on the
    // divider. The heads are 4 px at the default font and 5 px from about
    // 21 pt, so the gaps they need grow no sooner than the font's own
    // (from 12 pt they made the queue's least width some 14 px wider at
    // 16 pt, which took it from the sidebar). At 24 pt the ring and the
    // bar are 2 px and
    // 3 px: the frame is 15 × 21 px with an 11 px mark at the default font,
    // and 21 × 29 px with a 15 × 17 px mark at 24 pt (with 4 px heads there,
    // a 19 × 27 px frame beside 32 px labels was easy to pass over; larger
    // heads took the room the queue's totals and the narrow queue's Artist
    // need).
    // Odd sizes, so they centre on the 1 px divider. The frame gives the
    // handle the queue's focus ring, as the rows have it (the mark alone, 11
    // px, was easy to lose at the size of the window after a row's ring;
    // before it, a ring around the whole header cell with 2 px arrowheads
    // read as a focused column label, a 2 px pill around the divider as a
    // "‖" glyph, a solid bar as a table rule, and heads on the bar joined it
    // into a diamond).
    readonly property int resizeArrowHead: root.sizeScale >= 1.75 ? 5 : 4
    readonly property int resizeArrowHeadHeight: 2 * root.resizeArrowHead - 1
    readonly property int resizeBarWidth: 2 * root.ringWidth - 1
    readonly property int resizeMarkWidth: 2 * root.resizeArrowHead + 2 + root.resizeBarWidth
    readonly property int resizeMarkHeight: root.resizeArrowHeadHeight + 4 * root.ringWidth
    readonly property int resizeFrameWidth: root.resizeMarkWidth + 2 * (1 + root.ringWidth)
    // About 1.4 times as tall as it is wide, and odd.
    readonly property int resizeFrameHeight: 2 * Math.floor(0.7 * root.resizeFrameWidth) + 1
    // The gap the frame needs: the frame and handleClearance either side of
    // it, 4 px at the default font, growing with it to half as much again
    // at 24 pt, 6 px, so the frame stands apart from the column's label
    // (2 px, and 4 px at 24 pt, left it crowding the label's first letter).
    // The compact
    // columns, whose gaps are the gutter, keep 2 px, and their room for
    // Artist.
    readonly property int leastHandleClearance: 2
    readonly property int standardHandleClearance: Math.max(4, Math.round(2 + 2 * Math.min(root.sizeScale, 2)))
    readonly property int handleClearance: root.compactColumns ? root.leastHandleClearance
                                                               : root.standardHandleClearance
    readonly property int handleGutter: root.resizeFrameWidth + 2 * root.handleClearance
    // The state glyph's and the number's columns, which the header and the
    // rows share.
    //
    // The state column holds two marks at fixed places, so that neither
    // moves when the other comes or goes: the state glyph (play, pause,
    // stop or the error mark) centred in a lane as wide as the error mark,
    // clear of the pane's seam, and after it the row's place among the
    // tracks marked to play next, right-aligned on one axis in every row
    // (in a shared cell, marking the playing row moved its play mark 7 px
    // toward the seam and set its place off the others' line). The place's
    // lane holds a digit at its size (Main sizes the column for it); a
    // longer place reaches back into the glyph's lane, which is empty on
    // all but the playing row and an unreadable one, so it keeps its size
    // without widening the column. The compact column has no room for
    // both lanes, which would cost the names 16 px at 24 pt: there the
    // places keep their axis, and only a glyph with a place beside it moves
    // to the column's start to make room.
    readonly property real stateGlyphLaneStart: root.compactColumns ? 2 : Math.round(4 * root.sizeScale)
    readonly property real stateGlyphLaneCentre: root.stateGlyphLaneStart + root.errorGlyphSize / 2
    readonly property real playNextAxis: root.indicatorColumnWidth
        - (root.compactColumns ? 2 : Math.round(4 * root.sizeScale))
    // The state glyphs' middle, above the baseline of the figures beside
    // them: halfway between the middles of the row's number and its place,
    // which share that baseline. Centred on the row, the play mark sat
    // 5 px above a 24 pt place's middle.
    readonly property real figureMiddle: (numberDigitMetrics.tightBoundingRect.height
        + placeDigitMetrics.tightBoundingRect.height) / 4

    TextMetrics {
        id: numberDigitMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize
        font.features: root.uiPalette.tabularFigures
        text: "0"
    }
    TextMetrics {
        id: placeDigitMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.weight: Font.DemiBold
        font.features: root.uiPalette.tabularFigures
        text: "0"
    }
    readonly property real indicatorColumnWidth: root.compactColumns
        ? root.compactIndicatorColumnWidth : root.playlistIndicatorColumnWidth
    readonly property real orderColumnWidth: root.compactColumns
        ? root.compactOrderColumnWidth : root.playlistOrderColumnWidth
    // The narrow queue at a large font, where the gaps and the columns
    // of the font would leave Artist less than its sixteen characters (at
    // 24 pt in 1000 px the state glyph, the number and the gap before the
    // title took 132 px, for a one-digit number, and Artist showed four
    // letters of a name beside elided titles). There the columns are
    // compact, and the room goes to the names, the title's first: the
    // state glyph's column is the error mark's, the largest, with 2 px at
    // either side; the number's is its widest, of at least two digits,
    // with 6 px before it; the gap before the title is 12 px, those before
    // the other columns hold the resize handles' frames (handleGutter), and
    // Length has its least width. The title keeps its usual minimum, and Artist shows where
    // what is left holds ten characters of a name, and no fewer than
    // 120 px; otherwise the title has the row (at 120 px Artist showed
    // "The Q…" on every row). At the default font the columns are the
    // design's, so it is only for a larger one.
    readonly property bool compactColumns: root.uiPalette.fontScale > 1
        && root.standardArtistRoom < root.minimumArtistColumnWidth
    readonly property real compactGap: Math.min(12, root.standardColumnGap)
    readonly property real compactIndicatorColumnWidth: Math.min(root.playlistIndicatorColumnWidth,
        root.errorGlyphSize + 4)
    // No wider, with the state column, than the two columns are at rest:
    // the number's alone is narrower there now that the state column holds
    // the places to play next.
    readonly property real compactOrderColumnWidth: Math.min(root.playlistOrderColumnWidth
        + root.playlistIndicatorColumnWidth - root.compactIndicatorColumnWidth,
        Math.ceil(widestOrderMetrics.advanceWidth) + 6)
    readonly property real compactMinimumArtistColumnWidth: Math.max(120, root.minimumShownTextColumnWidth,
        Math.ceil(columnFontMetrics.averageCharacterWidth * 10))
    readonly property bool compactArtistFits: root.width - root.compactIndicatorColumnWidth
        - root.compactOrderColumnWidth - root.compactGap - 2 * root.handleGutter - root.minimumTitleColumnWidth
        - root.compactMinimumArtistColumnWidth - root.minimumLengthColumnWidth - root.rightPadding >= 0
    // What the title at its minimum leaves Artist with the columns and
    // gaps of the font.
    readonly property real standardArtistRoom: root.width - root.standardReservedColumnsWidth
        - root.minimumTitleColumnWidth - root.standardColumnGap
    // From the length's right end to the queue's: the scrollbar's lane,
    // which keeps its 8 px at any font, and a 16 px inset that grows with
    // the font to half as much again, 24 px at 24 pt. Scaled as one, the
    // two made 48 px at 24 pt, a gutter twice the lane's beside a column
    // set that dropped Album and Artist for want of room.
    readonly property real rightPadding: playlistVerticalScrollBar.lane
        + Math.round(16 * Math.min(root.sizeScale, 1.5))
    // The share of the text columns' room Artist and Album have by default;
    // the title has the rest, 45%. Half left a gap after short titles and
    // elided artists at a large font while the title had room; these give
    // Artist and Album about 24 px more each at 1600 px.
    readonly property real defaultArtistColumnShare: 0.283
    readonly property real defaultAlbumColumnShare: 0.263
    readonly property real defaultTitleColumnShare: 1 - root.defaultArtistColumnShare - root.defaultAlbumColumnShare
    // What Title, Artist and Album share: the table, less the columns that
    // have their room first and the gaps before Artist and Album.
    readonly property real defaultTextColumnsRoom: Math.max(0,
        root.width - root.reservedColumnsWidth - 2 * root.unclaimedColumnGap)
    // Artist by default: its share, or, where that is narrower, as with a
    // large font, minimumArtistColumnWidth, which the title gives way to
    // as far as its own minimum (at 24 pt Artist showed eleven
    // characters of a name beside a title column twice as wide as its
    // titles).
    // The compact columns keep Artist its least there.
    readonly property real defaultArtistColumnWidth: Math.max(
        root.defaultTextColumnWidth(root.defaultArtistColumnShare),
        Math.min(root.minimumArtistColumnWidth, root.artistRoomAtTitleMinimum),
        root.compactColumns ? root.compactMinimumArtistColumnWidth : 0)
    // The width Artist takes from the title before Artist's share: sixteen
    // characters of the font, as many as most artists' names have; under
    // its share with the default font but in the narrowest windows.
    readonly property real minimumArtistColumnWidth: Math.ceil(columnFontMetrics.averageCharacterWidth * 16)
    // What the title leaves Artist at the title's minimum, with Album and
    // Length at their defaults.
    readonly property real artistRoomAtTitleMinimum: Math.floor(root.width - root.reservedColumnsWidth
        - root.minimumTitleColumnWidth - root.unclaimedColumnGap
        - (root.albumColumnVisible ? root.unclaimedColumnGap + root.sharedAlbumColumnWidth : 0))
    // Album by default: its share, less what the header's summary claims.
    readonly property real sharedAlbumColumnWidth: root.defaultTextColumnWidth(root.defaultAlbumColumnShare)
    readonly property real defaultAlbumColumnWidth: root.sharedAlbumColumnWidth - root.albumClaim
    // Length: its longest value and two characters' room before it, apart
    // from the album; about 56 px at the default font. The widths that
    // decide which columns show, and the window's minimum, count it so.
    readonly property real measuredLengthColumnWidth: Math.max(root.minimumLengthColumnWidth,
        Math.ceil(lengthValueMetrics.advanceWidth + 2 * columnFontMetrics.averageCharacterWidth))
    // Shown, Length has its least width: its heading or its longest value.
    // The gap before it, which holds its resize handle's focus mark, keeps
    // it apart from the album (its two characters' room besides put the
    // divider about 28 px from the right-aligned heading, against 8 px for
    // the other columns' left-aligned ones).
    readonly property real unclaimedLengthColumnWidth: root.minimumLengthColumnWidth
    // How far Length's divider is from the column's left edge: as far as
    // its right-aligned heading is from it at the least width, so the
    // divider is half a gap from the heading, as the others are from
    // theirs, and moves with the edge as the column is dragged wider.
    readonly property real lengthHandleLead: Math.max(0,
        root.minimumLengthColumnWidth - Math.ceil(lengthHeaderMetrics.advanceWidth))
    // At its least width already, Length gives the summary nothing.
    readonly property real defaultLengthColumnWidth: root.unclaimedLengthColumnWidth
    readonly property real artistColumnWidth: root.columnWidths.artist
    readonly property real albumColumnWidth: root.columnWidths.album
    readonly property real lengthColumnWidth: root.columnWidths.length
    // What the columns other than Title, Artist and Album take, which they
    // have first: the glyph and number columns, Length at its measured
    // width, the gaps before the title and Length, and the right padding,
    // before the header's summary claims any of it, so that what it claims
    // goes to the title and not to Artist's and Album's shares.
    // Length counts with its two characters' room, which it no longer
    // shows: that goes to the title, as the summary's claim on it did,
    // and not to Artist's and Album's shares.
    readonly property real reservedColumnsWidth: root.indicatorColumnWidth
        + root.orderColumnWidth + root.unclaimedTitleGap + root.unclaimedColumnGap
        + (root.compactColumns ? root.minimumLengthColumnWidth : root.measuredLengthColumnWidth)
        + root.rightPadding

    // The header's summary, "Queue 50 tracks · 1:05:52", has the first
    // claim on the room the columns pad themselves with, so that the queue's
    // length is not dropped where the columns' padding would hold it (at
    // 24 pt the wide window showed the track count alone while the narrow
    // one, without Artist and Album, showed both). Where the title column,
    // with the columns at their default widths, is narrower than the
    // summary, it takes the difference: first from the gaps where they are
    // wider than 20 px, or than leaves the handles' frames 4 px clear
    // (summaryGapCap), between columns and 18 px before the title, evenly;
    // then from Album's default width, down to nine characters (Length is
    // at its least width already, and Artist keeps its sixteen: Album is
    // the column that drops first). Down to sixteen, Album had nothing to
    // give at 24 pt in the default window, under them already, and the
    // totals lost their duration; down to ten, they lost it again once the
    // handles' frames and the gap after "Queue" grew with the font.
    // A width the user gives a column replaces its default and is left out
    // of the claims, so they stay put while a column is dragged and once its
    // width is kept (counted, the gaps changed after the drag ended). Where
    // that is not enough, the summary drops its parts as before. The
    // summary is measured for no fewer than 100 tracks and no less than an
    // hour, so a smaller or shorter queue claims what one of that size
    // would. At the default font the gaps have no such room, and the
    // summary fits. The summary keeps summaryStop clear of the gap after
    // the title column, where the Artist handle's focus frame shows.
    readonly property real summaryWidth: Math.ceil(summaryTitleMetrics.advanceWidth)
        + queueRegionHeader.totalsGap + Math.ceil(summaryTotalsMetrics.advanceWidth) + root.summaryStop
    // Between the summary's room and the handle's gutter: 4 px at the
    // default font, 8 px at 24 pt, so the totals end well before the
    // focused handle's frame, which sits nearer the label it resizes (at
    // 24 pt the frame touched both "1:05:52" and "Artist"). Short of room,
    // the totals drop their parts first, and "Queue" elides last.
    readonly property real summaryStop: Math.round(4 * root.sizeScale)
    // The title column with the gaps and the columns' defaults unclaimed.
    readonly property real unclaimedTitleColumnWidth: {
        let width = root.width - root.rightPadding - root.indicatorColumnWidth - root.orderColumnWidth
            - root.unclaimedTitleGap
        for (const column of root.resizableColumns) {
            width -= root.unclaimedColumnGap + root.unclaimedColumnWidth(column)
        }
        return width
    }
    readonly property real summaryShortfall: Math.max(0, root.summaryWidth - root.unclaimedTitleColumnWidth)
    // No narrower than the handles' focus marks need.
    // The gaps give no more than leaves the handles' frames 4 px clear of
    // the labels (or the compact columns' 2 px), as before the frames grew
    // with the font: at 24 pt the default window keeps the totals whole
    // that way, and wider windows keep the full clearance.
    readonly property real summaryGapCap: Math.max(20, root.resizeFrameWidth
        + 2 * Math.min(4, root.handleClearance))
    readonly property real summaryTitleGapCap: 18
    readonly property real columnGapSlack: Math.max(0, root.unclaimedColumnGap - root.summaryGapCap)
    readonly property real titleGapSlack: Math.max(0, root.unclaimedTitleGap - root.summaryTitleGapCap)
    readonly property real gapSlack: root.titleGapSlack + root.resizableColumns.length * root.columnGapSlack
    readonly property real gapClaimShare: root.gapSlack > 0
        ? Math.min(1, root.summaryShortfall / root.gapSlack) : 0
    readonly property real titleGapClaim: Math.ceil(root.titleGapSlack * root.gapClaimShare)
    readonly property real columnGapClaim: Math.ceil(root.columnGapSlack * root.gapClaimShare)
    readonly property real shortfallAfterGaps: Math.max(0, root.summaryShortfall - root.titleGapClaim
        - root.resizableColumns.length * root.columnGapClaim)
    readonly property real albumClaim: !root.albumColumnVisible ? 0
        : Math.min(root.shortfallAfterGaps,
                   Math.max(0, root.sharedAlbumColumnWidth - root.leastClaimedAlbumColumnWidth))
    readonly property real leastClaimedAlbumColumnWidth: Math.ceil(columnFontMetrics.averageCharacterWidth * 9)

    TextMetrics {
        id: summaryTitleMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.weight: Font.DemiBold
        text: root.regionTitle
    }
    TextMetrics {
        id: summaryTotalsMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.features: root.uiPalette.tabularFigures
        text: root.queueTotalsText(Math.max(100, root.uiBridge.queueLength),
            (root.uiBridge.queueDurationText || "").length >= 7 ? root.uiBridge.queueDurationText : "0:00:00")
    }
    // The same with the gaps and Length of the font, which decide which
    // columns show.
    readonly property real standardReservedColumnsWidth: root.playlistIndicatorColumnWidth
        + root.playlistOrderColumnWidth + root.standardTitleGap + root.standardColumnGap
        + root.measuredLengthColumnWidth + root.rightPadding
    // Album drops first, as in a narrow window: it shows only where half
    // the table, less the columns that have their room first, would still
    // hold the title at its minimum, so a narrow window gives the title
    // the room rather than three cramped columns.
    readonly property bool albumColumnVisible: !root.compactColumns
        && root.standardArtistRoom >= root.minimumShownTextColumnWidth
        && root.width / 2 - root.standardReservedColumnsWidth >= root.minimumTitleColumnWidth
    // Artist drops next, when what the title leaves would show only a few
    // of its characters, as in a narrow window, or, with the compact
    // columns, fewer than ten.
    readonly property bool artistColumnVisible: root.compactColumns
        ? root.compactArtistFits
        : root.standardArtistRoom >= root.minimumShownTextColumnWidth
    // The least width at which the queue shows all its columns: Album,
    // the first to drop, shows from here (albumColumnVisible). The number
    // column is counted as the queue's minimum counts it, for up to 99,999
    // tracks, so that it does not change as tracks are queued. The window
    // gives the library pane more than its share only past this.
    readonly property real widthWithAllColumns: Math.ceil(2 * (root.playlistIndicatorColumnWidth
        + root.minimumOrderColumnWidth + root.standardTitleGap + root.standardColumnGap + root.measuredLengthColumnWidth
        + root.rightPadding + root.minimumTitleColumnWidth))
    readonly property var resizableColumns: root.albumColumnVisible
        ? ["artist", "album", "length"]
        : (root.artistColumnVisible ? ["artist", "length"] : ["length"])
    // The narrowest Artist and Album can be dragged: a few characters, and
    // no narrower than the backend keeps. Length keeps room for its
    // heading and the longest length it shows.
    readonly property real minimumResizedColumnWidth: Math.max(
        16, Math.ceil(columnFontMetrics.averageCharacterWidth * 4))
    // The narrowest Artist is shown at.
    readonly property real minimumShownTextColumnWidth: Math.ceil(columnFontMetrics.averageCharacterWidth * 6)
    readonly property real minimumLengthColumnWidth: Math.max(16, Math.ceil(Math.max(
        lengthHeaderMetrics.advanceWidth,
        lengthValueMetrics.advanceWidth)))

    // Artist's or Album's default: its share of the text columns' room.
    function defaultTextColumnWidth(share) {
        return Math.max(root.minimumResizedColumnWidth, Math.round(root.defaultTextColumnsRoom * share))
    }
    // How far Left or Right moves a focused handle.
    readonly property real keyboardResizeStep: Math.max(
        1, Math.round(columnFontMetrics.averageCharacterWidth))
    // The widest a column is kept, as wide as the backend saves:
    // BinaryBridgeCodec::kMaxQueueColumnWidth.
    readonly property real maximumResizedColumnWidth: 4096
    // The width Artist, Album and Length share, which leaves the title its
    // minimum.
    readonly property real resizableColumnsRoom: Math.max(0, queueHeaderRow.width
        - root.indicatorColumnWidth - root.orderColumnWidth
        - root.titleGap - root.minimumTitleColumnWidth
        - root.resizableColumns.length * root.columnGap)
    // The column whose handle is being dragged, or moved with the keys; its
    // preferred width until the drag ends and the width is kept; and, from
    // when the drag started, its preferred width, its edge's distance from
    // the columns' right end (see columnEdgeOffset), how far the drag has
    // moved the edge, and whether the columns were giving way.
    property string resizingColumn: ""
    property real resizingWidth: 0
    property real resizeStartWidth: 0
    property real resizeStartEdge: 0
    property real resizeDelta: 0
    property bool resizeStartedCompressed: false

    // The default width of `column` before the header's summary claims any
    // room.
    function unclaimedColumnWidth(column) {
        if (column === "artist") {
            return root.defaultArtistColumnWidth
        }
        return column === "album" ? root.sharedAlbumColumnWidth : root.unclaimedLengthColumnWidth
    }

    function defaultColumnWidth(column) {
        if (column === "artist") {
            return root.defaultArtistColumnWidth
        }
        if (column === "album") {
            return root.defaultAlbumColumnWidth
        }
        return root.defaultLengthColumnWidth
    }

    function minimumColumnWidth(column) {
        return column === "length" ? root.minimumLengthColumnWidth : root.minimumResizedColumnWidth
    }

    function clampColumnWidth(column, width) {
        return Math.max(root.minimumColumnWidth(column),
                        Math.min(root.maximumResizedColumnWidth, width))
    }

    // The width the column would have with room enough: the one the user
    // gave it, or its default.
    function savedColumnWidth(column) {
        const saved = root.uiBridge.queueColumnWidths
            ? Number(root.uiBridge.queueColumnWidths[column])
            : 0
        return saved > 0 ? root.clampColumnWidth(column, saved) : root.defaultColumnWidth(column)
    }

    function preferredColumnWidth(column) {
        return root.resizingColumn === column
            ? root.resizingWidth
            : root.savedColumnWidth(column)
    }

    // The widths the columns are shown at for `preferred` widths. When the
    // queue is too narrow for them with the title at its minimum, as in a
    // window made smaller after a column was widened, each gives up a share
    // of what it has beyond its minimum, down to that minimum.
    function fittedColumnWidths(preferred) {
        const minimum = root.resizableColumns.map(root.minimumColumnWidth)
        const room = root.resizableColumnsRoom
        const total = preferred.reduce((sum, width) => sum + width, 0)
        if (total <= room) {
            return preferred
        }
        const slack = preferred.map((width, i) => Math.max(0, width - minimum[i]))
        const totalSlack = slack.reduce((sum, width) => sum + width, 0)
        if (totalSlack <= 0) {
            return preferred
        }
        const overflow = Math.min(total - room, totalSlack)
        return preferred.map((width, i) => width - overflow * slack[i] / totalSlack)
    }

    readonly property var columnWidths: {
        const widths = root.fittedColumnWidths(root.resizableColumns.map(root.preferredColumnWidth))
        const shown = {}
        root.resizableColumns.forEach((column, i) => shown[column] = Math.round(widths[i]))
        return {
            "artist": shown.artist !== undefined ? shown.artist : 0,
            "album": shown.album !== undefined ? shown.album : 0,
            "length": shown.length
        }
    }

    // How far the left edge of `column`, where its handle is, is from the
    // right end of the columns when it has the preferred width `width` and
    // the others theirs: the shown widths of it and the columns after it.
    function columnEdgeOffset(column, width) {
        const preferred = root.resizableColumns.map(
            name => name === column ? width : root.savedColumnWidth(name))
        return root.fittedColumnWidths(preferred)
            .slice(root.resizableColumns.indexOf(column))
            .reduce((sum, shown) => sum + shown, 0)
    }

    // The preferred width of `column`, from `from` towards `to`, that puts
    // its edge `offset` from the right end, or as near as `to` lets it. The
    // offset never shrinks as the width grows, so halving the range finds
    // the width nearest `from`. Where the edge cannot move, as at the title's
    // minimum, that is `from`, so a drag past it changes nothing.
    function preferredWidthAtEdge(column, offset, from, to) {
        const widening = to > from
        const reachable = root.columnEdgeOffset(column, to)
        const goal = widening ? Math.min(offset, reachable) : Math.max(offset, reachable)
        const reaches = function(width) {
            const edge = root.columnEdgeOffset(column, width)
            return widening ? edge >= goal - 0.25 : edge <= goal + 0.25
        }
        if (reaches(from)) {
            return from
        }
        let near = from
        let far = to
        for (let step = 0; step < 40 && Math.abs(far - near) > 0.25; ++step) {
            const middle = (near + far) / 2
            if (reaches(middle)) {
                far = middle
            } else {
                near = middle
            }
        }
        return far
    }

    function beginColumnResize(column) {
        if (root.resizingColumn !== column) {
            root.finishColumnResize()
            // Read before the column follows resizingWidth.
            const preferred = root.savedColumnWidth(column)
            root.resizeStartEdge = root.columnEdgeOffset(column, preferred)
            root.resizeStartedCompressed = root.resizableColumns
                .map(root.savedColumnWidth)
                .reduce((sum, width) => sum + width, 0) > root.resizableColumnsRoom
            root.resizeStartWidth = preferred
            root.resizingWidth = preferred
            root.resizeDelta = 0
            root.resizingColumn = column
        }
    }

    // Move the column's edge, its handle, `delta` to the left of where the
    // drag started, or as far as the columns let it: the preferred width
    // changes so the edge follows the pointer. A drag that started with room
    // enough stops where the title reaches its minimum; one where the columns
    // gave way takes from the columns after the edge, down to their minimums.
    function resizeColumnBy(column, delta) {
        root.beginColumnResize(column)
        root.resizeDelta = delta
        const start = root.resizeStartWidth
        if (delta === 0) {
            root.resizingWidth = start
            return
        }
        let limit = delta > 0 ? root.maximumResizedColumnWidth : root.minimumColumnWidth(column)
        if (delta > 0 && !root.resizeStartedCompressed) {
            let others = 0
            for (const name of root.resizableColumns) {
                if (name !== column) {
                    others += root.savedColumnWidth(name)
                }
            }
            limit = Math.max(start, Math.min(limit, root.resizableColumnsRoom - others))
        }
        root.resizingWidth = Math.round(root.clampColumnWidth(column,
            root.preferredWidthAtEdge(column, root.resizeStartEdge + delta, start, limit)))
    }

    // Keep the width the drag ended at, once per drag, if it changed.
    function finishColumnResize() {
        const column = root.resizingColumn
        if (column === "") {
            return
        }
        const width = Math.round(root.resizingWidth)
        if (width !== Math.round(root.resizeStartWidth)) {
            root.uiBridge.setQueueColumnWidth(column, width)
        }
        root.resizingColumn = ""
    }

    function cancelColumnResize() {
        root.resizingColumn = ""
    }

    function restoreDefaultColumnWidth(column) {
        root.cancelColumnResize()
        root.uiBridge.setQueueColumnWidth(column, 0)
    }
    // The narrowest the queue gets: every column, and a title column wide
    // enough to tell the tracks apart. The number column is counted for
    // queues of up to 99,999 tracks rather than at its width now, so that
    // the window's minimum does not change as tracks are queued, and the
    // default widths of the others, so that it does not change as they are
    // resized either: narrower windows shrink resized columns.
    // The title's is 240 px at the default font, smaller with a smaller one;
    // a larger font keeps 240 px as long as it holds a dozen characters, so
    // that a narrow window at a large font has room for the other columns.
    readonly property real minimumTitleColumnWidth: Math.ceil(Math.min(240 * root.sizeScale,
        Math.max(240, columnFontMetrics.averageCharacterWidth * 12)))
    readonly property real minimumOrderColumnWidth: Math.ceil(columnFontMetrics.averageCharacterWidth * 6.5)
    // Without Album, and the title at its minimum: with Artist at
    // minimumArtistColumnShare of the width and Length at its default, or, where that
    // is wider than minimumWidthLimit, without Artist, as wide as the limit
    // allows. Without Artist, Length counts at its least width, its heading
    // or its longest value: in the narrowest queue it gives up the two
    // characters' room before it, as the resized columns give up theirs,
    // so that the narrow window at a large font, with the wider sidebar,
    // keeps the title at its minimum.
    readonly property real minimumTitleOnlyWidth: root.playlistIndicatorColumnWidth
        + root.minimumOrderColumnWidth + root.standardTitleGap + root.minimumTitleColumnWidth
        + root.standardColumnGap + root.minimumLengthColumnWidth + root.rightPadding
    readonly property real minimumWithArtistWidth: (root.minimumTitleOnlyWidth
        - root.minimumLengthColumnWidth + root.measuredLengthColumnWidth)
        / (1 - root.minimumArtistColumnShare)
    // The share of the width the narrowest queue is counted with for Artist:
    // the one it had before its default grew, so the window's
    // minimum width stays. There Artist gives way to the title's minimum.
    readonly property real minimumArtistColumnShare: 0.26
    readonly property real minimumContentWidth: Math.ceil(Math.min(
        root.minimumWithArtistWidth,
        Math.max(root.minimumTitleOnlyWidth, root.minimumWidthLimit)))

    FontMetrics {
        id: columnFontMetrics
        font: root.uiPalette.baseFont
    }

    TextMetrics {
        id: lengthHeaderMetrics
        font: lengthHeader.font
        text: lengthHeader.text
    }

    // The widest number the queue shows, of two digits at least, as the
    // rows draw it.
    TextMetrics {
        id: widestOrderMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize
        font.features: root.uiPalette.tabularFigures
        text: root.playlistOrderText(Math.max(9, root.uiBridge.queueLength - 1))
    }

    // The longest length the queue shows: an hour or more.
    TextMetrics {
        id: lengthValueMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize
        font.features: root.uiPalette.tabularFigures
        text: "0:00:00"
    }

    // The queue's totals, for its region header.
    readonly property string totalsText: root.uiBridge.queueLength > 0
        ? root.queueTotalsText(root.uiBridge.queueLength, root.uiBridge.queueDurationText || "0:00")
        : ""
    readonly property string regionTitle: I18n.i18nc("@title queue region", "Queue")
    function queueTotalsText(count, duration) {
        return I18n.i18ncp("@info queue length and total duration", "%1 track · %2", "%1 tracks · %2",
                           count, duration)
    }
    // No library folder and nothing queued: the queue shows the first steps.
    // Until the backend has read the library, no folder is not yet known,
    // and the queue shows neither message.
    readonly property bool libraryLoaded: root.uiBridge.libraryLoaded === true
    readonly property bool firstRun: root.libraryLoaded
        && root.uiBridge.queueLength === 0
        && root.uiBridge.libraryRootCount === 0
    // The header's column labels and their handles head the rows: they show
    // only while there are rows to head, so both empty states, the first run
    // and an empty queue, have "Queue" alone (over "The queue is empty" the
    // labels and their dividers headed nothing, and the two empty states
    // had two headers). Hidden, the labels keep their room, so the header
    // lays out as ever and nothing moves when they come but the labels
    // themselves; the hidden handles leave the Tab chain.
    readonly property bool columnLabelsShown: playlistView.count > 0

    // A track change: the row that was now fades its amber out as the row
    // that becomes now fades it in, over the same time on the same curve,
    // so no two rows are ever both fully amber (#373 Motion). With nothing
    // fading out, as at the first track, the new row is amber at once.
    // `nowRow` is the row that is amber, as last seen; the playing row's
    // index, path and state change together, and are read together here.
    // A row is matched by its index and its path, so an edit that moves
    // other rows to that index fades nothing, and only a row the queue
    // still has where it was fades.
    property var nowRow: null
    readonly property QtObject nowFade: queueNowFade

    Components.NowFadeOut {
        id: queueNowFade
        fadesIn: true
    }

    function followNowRow() {
        const index = root.uiBridge.playingQueueIndex
        const path = root.uiBridge.currentTrackPath || ""
        const state = root.uiBridge.playbackState || "Stopped"
        const was = root.nowRow
        if (was !== null && (index !== was.index || path !== was.path)
                && root.uiBridge.queuePathAt(was.index) === was.path) {
            root.nowFade.start(was)
        }
        root.nowRow = state !== "Stopped" && index >= 0
            ? {
                index: index,
                path: path,
                glyph: state === "Paused" ? "media-playback-pause" : "media-playback-start"
            }
            : null
    }

    readonly property int playingQueueIndex: root.uiBridge.playingQueueIndex
    readonly property string playingTrackPath: root.uiBridge.currentTrackPath || ""
    readonly property string playbackState: root.uiBridge.playbackState || "Stopped"
    onPlayingQueueIndexChanged: root.followNowRow()
    onPlayingTrackPathChanged: root.followNowRow()
    onPlaybackStateChanged: root.followNowRow()
    Component.onCompleted: root.followNowRow()

    // Where the list starts in the pane, and the height of its rows: the
    // default split puts the list on their grid.
    readonly property real listTop: queueHeader.implicitHeight
    readonly property real rowPitch: playlistView.rowHeight

    color: root.uiPalette.view
    SplitView.fillWidth: true
    SplitView.preferredHeight: root.preferredHeight
    // Its header and four rows, and never under 220 px: about eight rows
    // with the default font, and five at 24 pt. By default the least window
    // at 24 pt, 720 px high, gives it its header and five rows over the
    // visualization's minimum (Main's visualizationMinimumHeight).
    SplitView.minimumHeight: Math.max(220, 5 * root.uiPalette.rowHeight)

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // The region header: "Queue" and its totals where the Title label
        // would be, then the labels of Artist, Album and Length, with their
        // resize handles between the columns. The glyph and number columns
        // have no label, but for "Next" over the places to play next while
        // any track is marked.
        Item {
            id: queueHeader
            objectName: "queueHeader"
            Layout.fillWidth: true
            implicitHeight: root.uiPalette.rowHeight

            Components.RegionHeader {
                id: queueRegionHeader
                objectName: "queueRegionHeader"
                anchors.fill: parent
                uiPalette: root.uiPalette
                // Over the Title column, with rows or without: it is that
                // column's heading, and stays as tracks come (at the panes'
                // 12 px inset while empty, it jumped 54 px on the first
                // Play).
                leftInset: queueHeaderRow.x + titleHeader.x
                rightInset: Math.max(0, parent.width - (queueHeaderRow.x + titleHeader.x + titleHeader.width))
                    + root.summaryStop
                title: root.regionTitle
                totals: root.totalsText
            }

            RowLayout {
                id: queueHeaderRow
                anchors.fill: parent
                anchors.rightMargin: root.rightPadding
                // Above the region header's hairline.
                anchors.bottomMargin: 1
                spacing: 0
                // "Queue" heads the title column in every state, where it
                // always is; the labels and their handles come with the
                // first track (columnLabelsShown).

                Item {
                    id: indicatorHeader
                    objectName: "queueHeader_indicator"
                    Layout.preferredWidth: root.indicatorColumnWidth
                    Layout.fillHeight: true
                    Accessible.role: Accessible.ColumnHeader
                    // Both of the column's marks: what plays, and the
                    // places of the tracks marked to play next.
                    Accessible.name: I18n.i18nc("@title:column", "Playing and Play Next")
                    Accessible.ignored: !root.columnLabelsShown

                    // While any track is marked, the places' label: two
                    // columns of numbers sit side by side then, and this
                    // one says which order it is. A label like Artist's,
                    // in the secondary colour (in the accent it read as a
                    // link, a clickable "Next"). Centred over the places'
                    // digits, which it names (from the play mark's left
                    // edge, at 24 pt it sat over the play mark and ran on
                    // past the digits). A longer word keeps its size: it
                    // moves left, no further than the play mark's edge,
                    // clear of the pane's seam, and runs on into the
                    // number column's empty header, eliding at the gap
                    // before the queue's title. A queue with no marks has
                    // no label here, as before.
                    Text {
                        id: playNextHeaderLabel
                        objectName: "queueHeader_playNext"
                        readonly property real leftLimit: Math.round(root.stateGlyphLaneCentre
                                                                     - root.uiPalette.scaledSize(12) / 2)
                        readonly property real rightLimit: titleHeader.x - indicatorHeader.x
                            - Math.round(4 * root.sizeScale)
                        readonly property real centredX: Math.round(root.playNextAxis
                            - (placeDigitMetrics.advanceWidth + implicitWidth) / 2)
                        visible: root.uiBridge.playNextCount > 0
                        x: Math.max(leftLimit, Math.min(centredX, rightLimit - implicitWidth))
                        width: Math.max(0, Math.min(implicitWidth, rightLimit - x))
                        height: parent.height
                        verticalAlignment: Text.AlignVCenter
                        textFormat: Text.PlainText
                        text: I18n.i18nc("@title:column the places of the queue's tracks marked to play next",
                                         "Next")
                        elide: Text.ElideRight
                        font.family: root.uiPalette.baseFont.family
                        font.pointSize: root.uiPalette.smallPointSize
                        color: root.uiPalette.textSecondary
                        Accessible.ignored: true
                    }
                }

                Item {
                    id: orderHeader
                    objectName: "queueHeader_order"
                    Layout.preferredWidth: root.orderColumnWidth
                    Layout.fillHeight: true
                    Accessible.role: Accessible.ColumnHeader
                    Accessible.name: I18n.i18nc("@title:column", "Number")
                    Accessible.ignored: !root.columnLabelsShown
                }

                // The title column, which the region's name and totals fill.
                Item {
                    id: titleHeader
                    objectName: "queueHeader_title"
                    Layout.leftMargin: root.titleGap
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Accessible.role: Accessible.ColumnHeader
                    Accessible.name: I18n.i18nc("@title:column", "Title")
                    Accessible.ignored: !root.columnLabelsShown
                }

                Label {
                    id: artistHeader
                    objectName: "queueHeader_artist"
                    visible: root.artistColumnVisible
                    opacity: root.columnLabelsShown ? 1 : 0
                    Accessible.ignored: !root.columnLabelsShown
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@title:column", "Artist")
                    Layout.leftMargin: root.columnGap
                    Layout.preferredWidth: root.artistColumnWidth
                    elide: Text.ElideRight
                    // Not Qt.font(), which rounds to whole points.
                    font.family: root.uiPalette.baseFont.family
                    font.pointSize: root.uiPalette.smallPointSize
                    color: root.uiPalette.textSecondary
                }
                Label {
                    id: albumHeader
                    objectName: "queueHeader_album"
                    visible: root.albumColumnVisible
                    opacity: root.columnLabelsShown ? 1 : 0
                    Accessible.ignored: !root.columnLabelsShown
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@title:column", "Album")
                    Layout.leftMargin: root.columnGap
                    Layout.preferredWidth: root.albumColumnWidth
                    elide: Text.ElideRight
                    // Not Qt.font(), which rounds to whole points.
                    font.family: root.uiPalette.baseFont.family
                    font.pointSize: root.uiPalette.smallPointSize
                    color: root.uiPalette.textSecondary
                }
                Label {
                    id: lengthHeader
                    objectName: "queueHeader_length"
                    opacity: root.columnLabelsShown ? 1 : 0
                    Accessible.ignored: !root.columnLabelsShown
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@title:column", "Length")
                    Layout.leftMargin: root.columnGap
                    Layout.preferredWidth: root.lengthColumnWidth
                    horizontalAlignment: Text.AlignRight
                    // Not Qt.font(), which rounds to whole points.
                    font.family: root.uiPalette.baseFont.family
                    font.pointSize: root.uiPalette.smallPointSize
                    color: root.uiPalette.textSecondary
                }
            }

            // The resize handles over the header, one Tab stop in the
            // header's place, before the rows, as the header is above them:
            // Tab goes from the library to the handles and on to the rows.
            // Three stops, after the rows, sent the focus back up to the
            // header and added two stops to every lap. The stop is the
            // handle last focused, or the first shown: only it is in the
            // Tab chain, and Up and Down move the focus to the handle
            // before or after it, as Left and Right resize its column.
            Item {
                id: columnHandles
                objectName: "queueColumnHandles"
                anchors.fill: parent

                // The column whose handle has the group's Tab stop.
                property string tabColumn: "artist"
                readonly property var shownColumns: root.columnLabelsShown ? root.resizableColumns : []
                readonly property string tabStopColumn:
                    columnHandles.shownColumns.indexOf(columnHandles.tabColumn) >= 0
                    ? columnHandles.tabColumn
                    : (columnHandles.shownColumns.length > 0 ? columnHandles.shownColumns[0] : "")

                // Focus the handle `step` columns from `column`'s, if there
                // is one.
                function focusNeighbour(column, step) {
                    const columns = columnHandles.shownColumns
                    const index = columns.indexOf(column) + step
                    if (index < 0 || index >= columns.length) {
                        return
                    }
                    for (let i = 0; i < columnHandleRepeater.count; ++i) {
                        const handle = columnHandleRepeater.itemAt(i)
                        if (handle && handle.column === columns[index]) {
                            handle.forceActiveFocus(Qt.TabFocusReason)
                            return
                        }
                    }
                }

                // A handle on the left of each resizable column, in the gap
                // before it: the title fills the width the others leave, so
                // dragging it left widens the column after it. Double-click,
                // or Home, restores the column's default width; Left and Right
                // move it from the keyboard. It shows only under the pointer
                // and with keyboard focus.
                Repeater {
                    id: columnHandleRepeater
                    model: [
                        { "column": "artist", "label": I18n.i18nc("@title:column", "Artist"), "header": artistHeader },
                        { "column": "album", "label": I18n.i18nc("@title:column", "Album"), "header": albumHeader },
                        { "column": "length", "label": I18n.i18nc("@title:column", "Length"), "header": lengthHeader }
                    ]

                    delegate: Item {
                        id: resizeHandle
                        objectName: "queueColumnHandle_" + modelData.column
                        required property var modelData
                        readonly property string column: modelData.column
                        readonly property bool highlighted: resizeMouseArea.containsMouse
                            || resizeMouseArea.pressed || resizeHandle.activeFocus
                        // Where the pointer was when the drag started, in the
                        // pane, which stays put as the columns move.
                        property real pressX: 0

                        visible: modelData.header.visible && root.columnLabelsShown
                        // Hidden, as when the queue is emptied or its column drops,
                        // it is disabled too, which takes the keyboard focus from it
                        // (a hidden item keeps it, and its keys went on resizing
                        // the column); a focused handle hands it to the rows.
                        enabled: visible
                        // On whole pixels, the divider's pixel in the middle of
                        // the gap.
                        x: Math.round(queueHeaderRow.x + modelData.header.x - root.columnGap / 2 - 0.5
                                      + (modelData.column === "length" ? root.lengthHandleLead : 0))
                            - resizeHandle.lineX
                        width: Kirigami.Units.largeSpacing
                        height: parent.height
                        // The focused handle is the stop until its focus goes:
                        // when the queue empties, the columns can hide before
                        // `enabled` takes the focus, and Qt refuses to take a
                        // focused item out of the chain.
                        activeFocusOnTab: enabled && (activeFocus
                            || columnHandles.tabStopColumn === resizeHandle.column)

                        Accessible.role: Accessible.Separator
                        readonly property string actionText: I18n.i18nc("@action %1 is a column title",
                            "Resize the %1 column", modelData.label)
                        readonly property string keysText: I18n.i18nc("@info",
                            "Left or Right to resize, Home for the default width, Up or Down for another column")
                        Accessible.name: resizeHandle.actionText
                        Accessible.description: resizeHandle.keysText
                        Accessible.focusable: true

                        // The divider's x, on a whole pixel, mid-gap.
                        readonly property real lineX: Math.floor(width / 2)

                        // The divider: 1 px in the tertiary text colour under the
                        // pointer (the seam colour, 1.5:1, barely showed), the
                        // focus colour while dragged. Keyboard focus shows the
                        // resize mark instead.
                        Rectangle {
                            objectName: "queueColumnHandleLine"
                            x: resizeHandle.lineX
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            anchors.topMargin: Kirigami.Units.smallSpacing
                            anchors.bottomMargin: Kirigami.Units.smallSpacing
                            width: 1
                            visible: resizeHandle.highlighted && !resizeHandle.activeFocus
                            color: resizeMouseArea.pressed ? root.uiPalette.focusRing : root.uiPalette.textTertiary
                        }

                        // At rest: a short stroke where the divider is, 12 px at
                        // the default font, centred on the labels, so a pointer user
                        // can find where to resize before crossing it (the boundary
                        // had nothing to aim at, and a 10 px stroke in the seam
                        // colour, 1.6:1, read as a faint table rule). Its own
                        // colour, 3.2:1 on the view, stays well under the labels'.
                        // It gives way to the divider under the pointer, while
                        // dragged and with focus.
                        Rectangle {
                            objectName: "queueColumnHandleRest"
                            x: resizeHandle.lineX
                            // Centred above the header's 1 px hairline.
                            y: Math.round((resizeHandle.height - 1 - height) / 2)
                            width: 1
                            height: root.uiPalette.scaledSize(12)
                            visible: !resizeHandle.highlighted
                            color: root.uiPalette.columnHandleRest
                        }

                        // With keyboard focus, the focus frame and the resize mark in
                        // it, over the divider's place, centred on the header's
                        // line. The divider gives way to the mark. The gap before
                        // the column (handleGutter) keeps the frame clear of the
                        // labels (handleClearance), so nothing moves when it shows.
                        Rectangle {
                            objectName: "queueColumnHandleFocusFrame"
                            width: root.resizeFrameWidth
                            height: root.resizeFrameHeight
                            x: resizeHandle.lineX - (width - 1) / 2
                            y: Math.max(0, Math.round((resizeHandle.height - 1 - height) / 2))
                            visible: resizeHandle.activeFocus
                            radius: 2 * root.ringWidth
                            color: "transparent"
                            border.width: root.ringWidth
                            border.color: root.uiPalette.focusRing
                            antialiasing: true
                            Accessible.ignored: true
                        }

                        Item {
                            id: resizeMark
                            objectName: "queueColumnHandleResizeMark"
                            readonly property real head: root.resizeArrowHead
                            readonly property real headHeight: root.resizeArrowHeadHeight
                            readonly property real middle: height / 2
                            width: root.resizeMarkWidth
                            height: root.resizeMarkHeight
                            x: resizeHandle.lineX - (width - 1) / 2
                            y: Math.max(1, Math.round((resizeHandle.height - 1 - height) / 2))
                            visible: resizeHandle.activeFocus
                            Accessible.ignored: true

                            Rectangle {
                                objectName: "queueColumnHandleFocus"
                                x: (resizeMark.width - width) / 2
                                width: root.resizeBarWidth
                                height: parent.height
                                color: root.uiPalette.focusRing
                            }

                            Shape {
                                anchors.fill: parent
                                preferredRendererType: Shape.CurveRenderer
                                antialiasing: true

                                ShapePath {
                                    strokeColor: "transparent"
                                    fillColor: root.uiPalette.focusRing
                                    // The left head, from its tip.
                                    startX: 0
                                    startY: resizeMark.middle
                                    PathLine { x: resizeMark.head; y: resizeMark.middle - resizeMark.headHeight / 2 }
                                    PathLine { x: resizeMark.head; y: resizeMark.middle + resizeMark.headHeight / 2 }
                                    PathLine { x: 0; y: resizeMark.middle }
                                    // The right head, from its tip.
                                    PathMove { x: resizeMark.width; y: resizeMark.middle }
                                    PathLine {
                                        x: resizeMark.width - resizeMark.head
                                        y: resizeMark.middle + resizeMark.headHeight / 2
                                    }
                                    PathLine {
                                        x: resizeMark.width - resizeMark.head
                                        y: resizeMark.middle - resizeMark.headHeight / 2
                                    }
                                    PathLine { x: resizeMark.width; y: resizeMark.middle }
                                }
                            }
                        }

                        // Keyboard focus says what the handle is, and its keys.
                        ToolTip.visible: resizeHandle.activeFocus && root.keyboardInUse
                        ToolTip.delay: Kirigami.Units.toolTipDelay
                        ToolTip.text: I18n.i18nc("@info:tooltip what a handle does, then its keys", "%1 · %2",
                            resizeHandle.actionText, resizeHandle.keysText)

                        MouseArea {
                            id: resizeMouseArea
                            anchors.fill: parent
                            hoverEnabled: true
                            preventStealing: true
                            cursorShape: Qt.SplitHCursor

                            onPressed: function(mouse) {
                                resizeHandle.pressX = mapToItem(root, mouse.x, 0).x
                                root.beginColumnResize(resizeHandle.column)
                            }
                            onPositionChanged: function(mouse) {
                                if (pressed && root.resizingColumn === resizeHandle.column) {
                                    const x = mapToItem(root, mouse.x, 0).x
                                    root.resizeColumnBy(resizeHandle.column, resizeHandle.pressX - x)
                                }
                            }
                            onReleased: root.finishColumnResize()
                            onCanceled: root.cancelColumnResize()
                            onDoubleClicked: root.restoreDefaultColumnWidth(resizeHandle.column)
                        }

                        function keyMovesFocus(event) {
                            return KeyUtils.isUnmodified(event)
                                && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                        }
                        function keyResizes(event) {
                            return KeyUtils.isUnmodified(event)
                                && (event.key === Qt.Key_Left || event.key === Qt.Key_Right
                                    || event.key === Qt.Key_Home)
                        }
                        // The keys move the focused handle rather than seeking.
                        Keys.onShortcutOverride: function(event) {
                            event.accepted = resizeHandle.keyResizes(event) || resizeHandle.keyMovesFocus(event)
                        }
                        Keys.onPressed: function(event) {
                            // Escape stops a row drag, as in the list, and
                            // otherwise clears the queue's selection here too.
                            if (event.key === Qt.Key_Escape && playlistView.draggingRow) {
                                playlistView.draggingRow.cancelDrag()
                                event.accepted = true
                                return
                            }
                            if (event.key === Qt.Key_Escape && KeyUtils.isUnmodified(event)) {
                                event.accepted = root.controller.clearSelectedRows()
                                return
                            }
                            if (resizeHandle.keyMovesFocus(event)) {
                                event.accepted = true
                                columnHandles.focusNeighbour(resizeHandle.column,
                                                             event.key === Qt.Key_Up ? -1 : 1)
                                return
                            }
                            if (!resizeHandle.keyResizes(event)) {
                                return
                            }
                            event.accepted = true
                            if (event.key === Qt.Key_Home) {
                                root.restoreDefaultColumnWidth(resizeHandle.column)
                                return
                            }
                            root.beginColumnResize(resizeHandle.column)
                            root.resizeColumnBy(resizeHandle.column, root.resizeDelta
                                + (event.key === Qt.Key_Left ? root.keyboardResizeStep : -root.keyboardResizeStep))
                        }
                        // A held key moves the handle until it is let go, when
                        // the width is kept.
                        Keys.onReleased: function(event) {
                            if (!event.isAutoRepeat && resizeHandle.keyResizes(event)) {
                                event.accepted = true
                                root.finishColumnResize()
                            }
                        }
                        onActiveFocusChanged: {
                            if (resizeHandle.activeFocus) {
                                columnHandles.tabColumn = resizeHandle.column
                            }
                            if (!resizeHandle.activeFocus && !resizeMouseArea.pressed) {
                                root.finishColumnResize()
                            }
                            if (!resizeHandle.activeFocus && !resizeHandle.enabled) {
                                playlistView.forceActiveFocus(Qt.OtherFocusReason)
                            }
                        }
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: playlistView
                objectName: "playlistView"
                // The controller scrolls and pages by it.
                readonly property real rowHeight: root.uiPalette.rowHeight
                anchors.fill: parent
                clip: true
                activeFocusOnTab: true
                model: root.uiBridge.queueRows
                // The row the keyboard is on is the view's current item,
                // which the view gives the focus within it, so Tab into the
                // queue lands on that row, and a screen reader reads its
                // title, artist and state, as the library's Tab stop reads
                // its row (it read "Queue, list" with no current item).
                currentIndex: root.controller.currentRowIndex
                boundsBehavior: Flickable.StopAtBounds
                boundsMovement: Flickable.StopAtBounds
                flickDeceleration: root.snappyScrollFlickDeceleration
                maximumFlickVelocity: root.snappyScrollMaxFlickVelocity
                pixelAligned: true
                cacheBuffer: 480
                Accessible.role: Accessible.List
                Accessible.name: I18n.i18nc("@label", "Queue")

                // Rows a drag drops elsewhere are where the pointer left
                // them at once, over the rows they displace, which slide
                // to their places. Only a drag's moves slide; the
                // controller tells which made the latest.
                readonly property int slideDuration: Kirigami.Units.shortDuration
                readonly property bool slidesMoves: root.controller.movesSlide
                    && playlistView.slideDuration > 0
                readonly property QtObject slideAnimation: queueSlideAnimation
                move: Transition {
                    objectName: "queueMoveTransition"
                    enabled: playlistView.slidesMoves
                    PropertyAction { property: "z"; value: 2 }
                }
                moveDisplaced: Transition {
                    objectName: "queueMoveDisplacedTransition"
                    enabled: playlistView.slidesMoves
                    SequentialAnimation {
                        PropertyAction { property: "z"; value: 1 }
                        NumberAnimation {
                            id: queueSlideAnimation
                            objectName: "queueMoveDisplacedAnimation"
                            property: "y"
                            duration: playlistView.slideDuration
                            easing.type: Easing.OutCubic
                        }
                    }
                }

                Component.onCompleted: root.controller.registerView(playlistView)
                // The keyboard comes in: a row shows where it is.
                onActiveFocusChanged: {
                    if (playlistView.activeFocus) {
                        root.controller.ensureCurrentRow()
                    }
                }

                // The row being dragged, which Escape stops.
                property var draggingRow: null

                // Q marks rows to play next, and J opens Find in Queue,
                // before a shortcut stored for either.
                Keys.onShortcutOverride: function(event) {
                    event.accepted = root.controller.isPlayNextKey(event)
                        || root.controller.isFindInQueueKey(event)
                }
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Escape && playlistView.draggingRow) {
                        playlistView.draggingRow.cancelDrag()
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Menu
                            || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
                        playlistView.openContextMenuForSelection()
                        event.accepted = true
                        return
                    }
                    root.controller.handlePlaylistKeyPress(event)
                }

                // Opens the context menu from the keyboard, for the selected track.
                function openContextMenuForSelection() {
                    const index = root.controller.primarySelectedIndex()
                    if (index < 0) {
                        return
                    }
                    playlistView.positionViewAtIndex(index, ListView.Contain)
                    const row = playlistView.itemAtIndex(index)
                    playlistContextMenu.rowIndex = index
                    // Under the row, at its title's left edge, as a
                    // pointer on the row would open it: at the row's start
                    // it lay against the pane's seam.
                    const titleX = queueHeaderRow.x + titleHeader.x
                    if (row) {
                        playlistContextMenu.popupAt(row, titleX, row.height)
                    } else {
                        playlistContextMenu.popupAt(playlistView, titleX, 0)
                    }
                }

                ScrollBar.vertical: Components.LaneScrollBar {
                    id: playlistVerticalScrollBar
                    objectName: "queueScrollBar"
                    uiPalette: root.uiPalette
                }
                // Where the rows' states end on the right while the
                // scrollbar shows: its lane and 2 px more, so the focus
                // ring, which the tint ends with, keeps 3 px clear of the
                // thumb at its widest (at the lane, 1 px off it, the two
                // read as touching). Without it, at the pane's edge.
                readonly property real rowStatesEnd: playlistVerticalScrollBar.visible
                    ? playlistVerticalScrollBar.lane + 2 : 0
                // The row under the pointer, if any: while it shows why it
                // is unreadable, the keyboard's row does not, so the list
                // gives one reason at a time.
                readonly property Item pointedRow: {
                    // Rows that move under a resting pointer, as an edit of
                    // the queue moves them, take or lose its hover.
                    playlistView.rowHoverChanges
                    return playlistPointerPosition.hovered
                        ? playlistView.itemAt(playlistPointerPosition.position.x + playlistView.contentX,
                                              playlistPointerPosition.position.y + playlistView.contentY)
                        : null
                }
                property int rowHoverChanges: 0

                HoverHandler {
                    id: playlistPointer
                }
                // The handler's point changes at every frame of playback,
                // with the pointer at rest (#907).
                HoverPosition {
                    id: playlistPointerPosition
                    handler: playlistPointer
                }

                // A click below the last row clears the selection, and so
                // does a right-click, as in Qt's item views; with Ctrl or
                // Shift it keeps it. The row the keyboard is on stays the
                // current one. The queue's menu acts only on rows, so no
                // menu opens there.
                TapHandler {
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onTapped: {
                        const tapped = point.position
                        if (playlistView.indexAt(tapped.x + playlistView.contentX,
                                                 tapped.y + playlistView.contentY) >= 0) {
                            return
                        }
                        playlistView.forceActiveFocus()
                        root.controller.clickEmptySpace(point.modifiers)
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.NoButton
                    preventStealing: true
                    onWheel: function(wheel) {
                        root.stepScrollView(playlistView, wheel, playlistView.rowHeight, 3)
                    }
                }

                delegate: Item {
                    id: playlistRow
                    objectName: "queueRow"
                    // The row's roles, or its object in a list of objects. A
                    // bare `title` would find the window's title in a list.
                    readonly property var rowValues: model.modelData
                        && typeof model.modelData === "object"
                        ? model.modelData
                        : model
                    readonly property string titleValue: rowValues.title || ""
                    readonly property string artistValue: rowValues.artist || ""
                    readonly property string albumValue: rowValues.album || ""
                    readonly property string lengthTextValue: rowValues.lengthText
                        || I18n.i18nc("@info:status no time", "–:––")
                    readonly property string pathValue: rowValues.path || ""
                    // The row's place among the rows marked to play next,
                    // from 1; 0 for a row not marked.
                    readonly property int playNextPlace: rowValues.playNext || 0
                    readonly property string playNextText: playNextPlace > 0
                        ? I18n.i18nc("@info accessible state of a queue row marked to play next, %1 is its place in their order",
                                     "plays next, number %1", playNextPlace)
                        : ""
                    readonly property bool isCurrentQueueRow: index === root.uiBridge.playingQueueIndex
                    // Playing or paused: amber marks only what is playing now.
                    readonly property bool isNow: isCurrentQueueRow
                        && root.uiBridge.playbackState !== "Stopped"
                    // The amber left on the row that was now, fading out
                    // after a track change; 0 on every other row.
                    readonly property real amberLeft: {
                        const fading = queueNowFade.target
                        return fading !== null && !isNow && index === fading.index
                            && pathValue === fading.path
                            ? queueNowFade.level : 0
                    }
                    // The share of its amber the row that is now has: less
                    // than 1 only while it takes it over from the row that
                    // was now.
                    readonly property real amberIn: isNow ? queueNowFade.levelIn : 0
                    readonly property string unreadableReason: root.errorController
                        && pathValue.length > 0
                        ? (root.errorController.unreadablePaths[pathValue] || "")
                        : ""
                    readonly property bool unreadable: unreadableReason.length > 0
                    // Why the row is unreadable shows for the pointer
                    // anywhere on it, unless it holds the row down, and
                    // for the keyboard on it, unless the pointer shows
                    // another row's.
                    readonly property bool reasonPointed: unreadable
                        && playlistRowMouseArea.containsMouse
                        && playlistRowMouseArea.pressedButtons === Qt.NoButton
                    readonly property bool reasonShown: reasonPointed
                        || (unreadable && rowCurrent
                            && !(playlistView.pointedRow !== null && playlistView.pointedRow !== playlistRow
                                 && playlistView.pointedRow.reasonPointed))
                    readonly property bool draggableQueueItem: true
                    readonly property int queueRowIndex: index
                    readonly property bool rowSelected: root.controller.isIndexSelected(index)
                    // The row the keyboard is on, in a queue with focus,
                    // while the keyboard is in use: a click selects with the
                    // tint alone.
                    readonly property bool rowCurrent: playlistView.activeFocus
                        && root.keyboardInUse
                        && index === root.controller.currentRowIndex
                    readonly property string playbackStateText: !isCurrentQueueRow
                        ? ""
                        : (root.uiBridge.playbackState === "Paused"
                            ? I18n.i18nc("@info accessible state of the current queue row", "paused")
                            : (root.uiBridge.playbackState === "Stopped"
                                ? I18n.i18nc("@info accessible state of the current queue row", "stopped")
                                : I18n.i18nc("@info accessible state of the current queue row", "playing")))
                    // Playing or paused, what the playback does; otherwise
                    // the error mark of an unreadable file before the stop
                    // mark, as a file that fails to play stays the
                    // current row, stopped, and the error says why
                    // (it showed the stop mark, with the
                    // error as its tooltip, until another row played).
                    readonly property bool showsError: !isNow && unreadable
                    readonly property string stateGlyph: isNow
                        ? (root.uiBridge.playbackState === "Paused"
                            ? "media-playback-pause" : "media-playback-start")
                        : (showsError
                            ? root.errorGlyph
                            : (isCurrentQueueRow ? "media-playback-stop" : ""))

                    width: ListView.view.width
                    height: playlistView.rowHeight
                    // Moved rows over the rows they displace; see the
                    // view's transitions.
                    z: 1

                    Accessible.role: Accessible.ListItem
                    // "Track 3: Title, Artist, Album, 4:05, paused": its
                    // place in words, not "3., Title, …".
                    Accessible.name: I18n.i18nc(
                        "@info:accessible a queue row: %1 is its place in the queue, %2 its title, "
                            + "artist, album, length and state, separated by commas",
                        "Track %1: %2",
                        root.playlistOrderText(index),
                        [
                            titleValue,
                            artistValue,
                            albumValue,
                            lengthTextValue,
                            playbackStateText,
                            playNextText,
                            unreadableReason
                        ].filter(function(part) { return part.length > 0 }).join(", "))
                    // A row takes the keyboard's focus, as the list's current
                    // row, as every other stop says it can.
                    Accessible.focusable: true
                    Accessible.selectable: true
                    Accessible.selected: rowSelected

                    Components.RowBackground {
                        id: playlistRowBackground
                        uiPalette: root.uiPalette
                        opaque: true
                        hovered: playlistRowMouseArea.containsMouse
                        hoverColor: root.uiPalette.rowHover
                        selected: playlistRow.rowSelected
                        // A selected row answers the pointer too, and
                        // its press, until a drag takes the row away.
                        selectedHover: true
                        pressed: (playlistRowMouseArea.pressedButtons & Qt.LeftButton) !== 0
                            && !playlistRowMouseArea.dragCancelled
                            && playlistView.draggingRow !== playlistRowMouseArea
                        active: playlistView.activeFocus
                        focused: playlistRow.rowCurrent
                        // Every state ends clear of the scrollbar's lane
                        // while it shows, and of its thumb.
                        scrollbarLane: playlistView.rowStatesEnd
                    }

                    // The cells are where the header's columns are, which
                    // the header lays out for every row; plain Text and
                    // icons in the shared palette's colours. They sit on
                    // whole pixels.
                    readonly property real cellY: Math.round((playlistRow.height - titleCell.implicitHeight) / 2)
                    readonly property color secondaryTextColor: playlistRow.rowSelected
                        ? root.uiPalette.textSecondarySelected
                        : root.uiPalette.textSecondary
                    readonly property color columnTextColor: playlistRow.unreadable
                        ? playlistRow.secondaryTextColor
                        : playlistRow.rowSelected ? root.uiPalette.textColumnSelected
                        : root.uiPalette.textColumn
                    // The amber of what plays, made readable on the
                    // selection as well.
                    readonly property color nowColor: playlistRow.rowSelected
                        ? root.uiPalette.nowSelected
                        : root.uiPalette.now

                    Item {
                        objectName: "queueCell_indicator"
                        x: queueHeaderRow.x + indicatorHeader.x
                        width: indicatorHeader.width
                        height: playlistRow.height

                        Kirigami.Icon {
                            id: rowStateGlyph
                            objectName: "queueRowState"
                            readonly property string glyph: playlistRow.stateGlyph
                            visible: glyph.length > 0
                            // Centred in its lane, whether or not the row
                            // is marked to play next, but in the compact
                            // column, where it makes room for the place.
                            x: root.compactColumns && playlistRow.playNextPlace > 0
                                ? root.stateGlyphLaneStart
                                : Math.round(root.stateGlyphLaneCentre - width / 2)
                            // On the figures' middle, on a whole pixel.
                            y: Math.round(orderCell.y + orderCell.baselineOffset - root.figureMiddle - height / 2)
                            // The error mark at the status bar's size, the
                            // transport's marks smaller, and the stop
                            // square smaller again, so that its solid ink
                            // does not outweigh the play and pause marks
                            // (at their size it read heaviest of the three).
                            width: playlistRow.showsError ? root.errorGlyphSize
                                : glyph === "media-playback-stop" ? root.uiPalette.scaledSize(10)
                                : root.uiPalette.scaledSize(12)
                            height: width
                            // At its size, which grows with the font
                            // (Kirigami drew the 29 px glyph of a
                            // 24 pt font at 22 px).
                            roundToIconSize: false
                            source: glyph
                            isMask: true
                            color: playlistRow.isNow
                                ? playlistRow.nowColor
                                : !playlistRow.showsError ? playlistRow.secondaryTextColor
                                : playlistRow.rowSelected ? root.uiPalette.negativeSelected
                                : root.uiPalette.negative
                            // The amber glyph fades in as the old row's
                            // fades out.
                            opacity: playlistRow.isNow ? playlistRow.amberIn : 1
                        }

                        // The row's place among the rows marked to play
                        // next, in its own lane after the state glyph's,
                        // on the line of the number beside it.
                        Components.PlayNextMark {
                            objectName: "queueRowPlayNext"
                            uiPalette: root.uiPalette
                            place: playlistRow.playNextPlace
                            count: root.uiBridge.playNextCount || 0
                            selected: playlistRow.rowSelected
                            // Under the pointer, and on the row's hover or
                            // press tint as long as it shows: its resting
                            // colour is short of the figures' contrast
                            // there.
                            hovered: playlistRowMouseArea.containsMouse || playlistRowBackground.hoverShown
                                || playlistRowBackground.pressed
                            visible: playlistRow.playNextPlace > 0 && playlistRow.amberLeft <= 0
                            // After the row's glyph, or from the column's
                            // inset where it has none.
                            x: rowStateGlyph.visible ? rowStateGlyph.x + rowStateGlyph.width
                                : root.compactColumns ? 0
                                : root.stateGlyphLaneStart
                            width: root.playNextAxis - x
                            y: orderCell.y + orderCell.baselineOffset - baselineOffset
                            height: implicitHeight
                            // The row's pointer area, over the cell, takes
                            // the hover: its pointer over the place's lane.
                            // An unreadable row's reason, shown for the
                            // pointer anywhere on the row, comes first.
                            // Over the number itself, not the glyph lane's
                            // room before a short one.
                            pointerOver: playlistRowMouseArea.containsMouse
                                && !playlistRow.reasonShown
                                && playlistRowMouseArea.mouseX >= parent.x + x + width - paintedWidth
                                && playlistRowMouseArea.mouseX < parent.x + x + width
                        }

                        // The glyph the row had while it was now, fading
                        // out over whatever it shows next.
                        Kirigami.Icon {
                            objectName: "queueRowFadingState"
                            visible: playlistRow.amberLeft > 0
                            x: Math.round(root.stateGlyphLaneCentre - width / 2)
                            y: Math.round(orderCell.y + orderCell.baselineOffset - root.figureMiddle - height / 2)
                            width: root.uiPalette.scaledSize(12)
                            height: root.uiPalette.scaledSize(12)
                            roundToIconSize: false
                            source: visible ? queueNowFade.target.glyph : ""
                            isMask: true
                            color: playlistRow.nowColor
                            opacity: playlistRow.amberLeft
                        }
                    }

                    // Why an unreadable row is marked (reasonShown), from
                    // its title, below it unless near the view's bottom,
                    // and clear of the playing row: on the 16 px glyph
                    // alone, the pointer had to find it, and the keyboard
                    // never could. Only such a row makes one.
                    Loader {
                        active: playlistRow.unreadable
                        sourceComponent: Components.RowReasonToolTip {
                            objectName: "queueRowReason"
                            row: playlistRow
                            x: titleCell.x
                            rowTop: playlistRow.y - playlistView.contentY
                            viewHeight: playlistView.height
                            room: playlistRow.width - playlistView.rowStatesEnd - titleCell.x
                                - Kirigami.Units.smallSpacing
                            // The rows are alike in height: the playing
                            // row is where its index puts it.
                            coversNow: function(top, bottom) {
                                if (root.uiBridge.playbackState === "Stopped"
                                        || root.uiBridge.playingQueueIndex < 0) {
                                    return false
                                }
                                const nowTop = (root.uiBridge.playingQueueIndex - playlistRow.queueRowIndex)
                                    * playlistRow.height
                                return nowTop < bottom && nowTop + playlistRow.height > top
                            }
                            visible: playlistRow.reasonShown
                            message: playlistRow.unreadableReason
                        }
                    }

                    Text {
                        id: orderCell
                        objectName: "queueCell_order"
                        x: queueHeaderRow.x + orderHeader.x
                        y: playlistRow.cellY
                        width: orderHeader.width
                        font.family: root.uiPalette.baseFont.family
                        font.pointSize: root.uiPalette.basePointSize
                        font.features: root.uiPalette.tabularFigures
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignRight
                        textFormat: Text.PlainText
                        text: root.playlistOrderText(index)
                        color: root.uiPalette.textTertiaryOn(playlistRow.rowSelected,
                            playlistRowMouseArea.containsMouse)
                    }

                    Text {
                        id: titleCell
                        objectName: "queueCell_title"
                        x: queueHeaderRow.x + titleHeader.x
                        y: playlistRow.cellY
                        width: titleHeader.width
                        font.family: root.uiPalette.baseFont.family
                        font.pointSize: root.uiPalette.basePointSize
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        textFormat: Text.PlainText
                        text: playlistRow.titleValue
                        readonly property color plainColor: playlistRow.unreadable
                            ? playlistRow.secondaryTextColor : root.uiPalette.text
                        // The title's share of amber, taken in by the row
                        // that becomes now as the row that was now gives it
                        // up. It sets the weight and the colour together, so
                        // the two change in the same frame: semibold while
                        // the title is mostly amber, which the two rows swap
                        // at the fade's midpoint.
                        readonly property real amber: playlistRow.isNow
                            ? playlistRow.amberIn : playlistRow.amberLeft
                        // Stopped, the loaded track keeps the weight without
                        // the amber, so it stays easy to find (in the plain
                        // weight, only a small grey square marked it). Not an
                        // unreadable one, which its error mark finds.
                        readonly property bool stoppedCurrent: playlistRow.isCurrentQueueRow
                            && !playlistRow.isNow && !playlistRow.unreadable
                        font.weight: amber >= 0.5 || stoppedCurrent ? Font.DemiBold : Font.Normal
                        color: amber >= 1
                            ? playlistRow.nowColor
                            : (amber > 0 ? ColorUtils.mixColor(plainColor, playlistRow.nowColor, amber) : plainColor)
                    }

                    Text {
                        objectName: "queueCell_artist"
                        visible: artistHeader.visible
                        x: queueHeaderRow.x + artistHeader.x
                        y: playlistRow.cellY
                        width: artistHeader.width
                        font: root.uiPalette.baseFont
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        textFormat: Text.PlainText
                        text: playlistRow.artistValue
                        color: playlistRow.columnTextColor
                    }

                    Text {
                        objectName: "queueCell_album"
                        visible: albumHeader.visible
                        x: queueHeaderRow.x + albumHeader.x
                        y: playlistRow.cellY
                        width: albumHeader.width
                        font: root.uiPalette.baseFont
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        textFormat: Text.PlainText
                        text: playlistRow.albumValue
                        color: playlistRow.columnTextColor
                    }

                    Text {
                        objectName: "queueCell_length"
                        x: queueHeaderRow.x + lengthHeader.x
                        y: playlistRow.cellY
                        width: lengthHeader.width
                        font.family: root.uiPalette.baseFont.family
                        font.pointSize: root.uiPalette.basePointSize
                        font.features: root.uiPalette.tabularFigures
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignRight
                        textFormat: Text.PlainText
                        text: playlistRow.lengthTextValue
                        color: playlistRow.secondaryTextColor
                    }

                    MouseArea {
                        id: playlistRowMouseArea
                        objectName: "queueRowPointerArea"
                        anchors.fill: parent
                        hoverEnabled: true
                        onContainsMouseChanged: playlistView.rowHoverChanges++
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        drag.target: (pressedButtons & Qt.LeftButton) ? playlistDragProxy : null
                        drag.smoothed: false

                        // Escape stopped this press's drag; the rest of the
                        // press does nothing.
                        property bool dragCancelled: false

                        function endDrag() {
                            playlistDragProxy.x = 0
                            playlistDragProxy.y = 0
                            if (playlistView.draggingRow === playlistRowMouseArea) {
                                playlistView.draggingRow = null
                            }
                        }

                        // Drops nothing and keeps the highlight.
                        function cancelDrag() {
                            dragCancelled = true
                            if (playlistDragProxy.Drag.active) {
                                playlistDragProxy.Drag.cancel()
                            }
                            root.controller.cancelRowPress()
                            endDrag()
                        }

                        onPressed: function(mouse) {
                            dragCancelled = false
                            playlistView.forceActiveFocus()
                            // The proxy starts under the pointer, so it is
                            // where the drag drops.
                            playlistDragProxy.x = mouse.x
                            playlistDragProxy.y = mouse.y
                            root.controller.pressRow(
                                index,
                                mouse.button,
                                mouse.modifiers || Qt.NoModifier)
                        }

                        onPositionChanged: {
                            if (drag.active && !dragCancelled && !playlistDragProxy.Drag.active) {
                                playlistDragProxy.Drag.active = true
                                playlistView.draggingRow = playlistRowMouseArea
                            }
                        }

                        onReleased: function(mouse) {
                            if (dragCancelled) {
                                endDrag()
                                return
                            }
                            const dragged = playlistDragProxy.Drag.active
                            if (dragged) {
                                playlistDragProxy.Drag.drop()
                            }
                            root.controller.releaseRow(index, dragged)
                            endDrag()
                        }

                        onCanceled: {
                            if (playlistDragProxy.Drag.active) {
                                playlistDragProxy.Drag.cancel()
                            }
                            root.controller.cancelRowPress()
                            endDrag()
                        }

                        onClicked: function(mouse) {
                            if (mouse.button === Qt.RightButton) {
                                playlistContextMenu.rowIndex = index
                                playlistContextMenu.popupAt(playlistRowMouseArea, mouse.x, mouse.y)
                            }
                        }

                        onDoubleClicked: function(mouse) {
                            if (mouse.button === Qt.LeftButton) {
                                root.controller.playAt(index)
                            }
                        }
                    }

                    // Queue rows drop only on the queue, so they drag within
                    // the window, where the drop area sees each move. The
                    // pointer moves the proxy; the row is what is dropped.
                    Item {
                        id: playlistDragProxy
                        x: 0
                        y: 0
                        width: 1
                        height: 1
                        visible: false
                        Drag.source: playlistRow
                        Drag.supportedActions: Qt.MoveAction
                    }
                }

                // The keys beside the items are what the queue does with them;
                // see KeyHintMenuItem.
                Components.AppMenu {
                    id: playlistContextMenu
                    objectName: "playlistContextMenu"
                    property int rowIndex: -1
                    // The rows Remove and Move act on: every selected row, when the
                    // menu's row is one of several selected; else its own.
                    readonly property bool actsOnSelection: playlistContextMenu.rowIndex >= 0
                        && root.controller.isIndexSelected(playlistContextMenu.rowIndex)
                        && root.controller.selectedIndices.length > 1

                    Components.KeyHintMenuItem {
                        objectName: "queuePlayItem"
                        text: I18n.i18nc("@action:inmenu", "Play")
                        icon.name: "media-playback-start"
                        keyHint: I18n.i18nc("@info:shortcut key name", "Enter")
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: {
                            if (playlistContextMenu.rowIndex >= 0) {
                                root.controller.playAt(playlistContextMenu.rowIndex)
                            }
                        }
                    }

                    Components.KeyHintMenuItem {
                        objectName: "queuePlayNextItem"
                        // Unmarks when every row it acts on is marked.
                        // Again as the marks change while the menu is open,
                        // such as when a marked row starts.
                        readonly property bool unmarks: playlistContextMenu.opened
                            && root.uiBridge.playNextCount > 0
                            && root.controller.allPlayNextOf(playlistContextMenu.rowIndex)
                        // Names how many rows it marks, as Move and
                        // Remove do. Unmarking takes the rows out of Play
                        // Next, in the feature's own name, as Edit's Clear
                        // Play Next does for all: "Don’t Play Next" read
                        // as a promise that the track would not play next,
                        // which the queue's own order can still make it.
                        text: playlistContextMenu.actsOnSelection
                            ? (unmarks
                                ? I18n.i18ncp("@action:inmenu", "Remove %1 Track from Play Next",
                                              "Remove %1 Tracks from Play Next",
                                              root.controller.selectedIndices.length)
                                : I18n.i18ncp("@action:inmenu", "Play %1 Track Next",
                                              "Play %1 Tracks Next",
                                              root.controller.selectedIndices.length))
                            : unmarks
                            ? I18n.i18nc("@action:inmenu", "Remove from Play Next")
                            : I18n.i18nc("@action:inmenu", "Play Next")
                        // Breeze's "add next" to a list for marking, the
                        // pair of Add to Queue's "add at the end" (a bare
                        // forward chevron, it echoed Move Up and Move Down
                        // below); its line glyph for "none" for unmarking
                        // (not Remove's red cross, which takes the track
                        // away).
                        icon.name: unmarks ? "dialog-cancel" : "media-playlist-append-next"
                        keyHint: I18n.i18nc("@info:shortcut key name", "Q")
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: root.controller.togglePlayNextOf(playlistContextMenu.rowIndex)
                    }

                    MenuSeparator {}

                    Components.AppMenuItem {
                        objectName: "queueShowInLibraryItem"
                        text: I18n.i18nc("@action:inmenu", "Show in Library")
                        // The library's tree, as the search result's item.
                        icon.name: "view-list-tree"
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: {
                            const path = root.uiBridge.queuePathAt(playlistContextMenu.rowIndex)
                            root.libraryController.showTrackInLibrary(path || "")
                        }
                    }

                    Components.AppMenuItem {
                        objectName: "queueOpenFolderItem"
                        text: I18n.i18nc("@action:inmenu", "Open Containing Folder")
                        icon.name: "folder-open"
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: {
                            const path = root.uiBridge.queuePathAt(playlistContextMenu.rowIndex)
                            if (path && path.length > 0) {
                                root.uiBridge.openContainingFolder(path)
                            }
                        }
                    }

                    Components.AppMenuItem {
                        objectName: "queueEditTagsItem"
                        text: I18n.i18nc("@action:inmenu", "Edit Tags…")
                        icon.name: "document-edit"
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: root.controller.openTagEditorForRow(playlistContextMenu.rowIndex)
                    }

                    MenuSeparator {}

                    Components.KeyHintMenuItem {
                        objectName: "queueMoveUpItem"
                        // Names how many rows it moves, as Remove does.
                        text: playlistContextMenu.actsOnSelection
                            ? I18n.i18ncp("@action:inmenu", "Move %1 Track Up", "Move %1 Tracks Up",
                                          root.controller.selectedIndices.length)
                            : I18n.i18nc("@action:inmenu", "Move Up")
                        icon.name: "go-up"
                        keyHint: root.moveUpKeyHint
                        enabled: root.controller.canMoveRowsOf(playlistContextMenu.rowIndex, -1)
                        onTriggered: root.controller.moveRowsOf(playlistContextMenu.rowIndex, -1)
                    }

                    Components.KeyHintMenuItem {
                        objectName: "queueMoveDownItem"
                        text: playlistContextMenu.actsOnSelection
                            ? I18n.i18ncp("@action:inmenu", "Move %1 Track Down", "Move %1 Tracks Down",
                                          root.controller.selectedIndices.length)
                            : I18n.i18nc("@action:inmenu", "Move Down")
                        icon.name: "go-down"
                        keyHint: root.moveDownKeyHint
                        enabled: root.controller.canMoveRowsOf(playlistContextMenu.rowIndex, 1)
                        onTriggered: root.controller.moveRowsOf(playlistContextMenu.rowIndex, 1)
                    }

                    Components.KeyHintMenuItem {
                        objectName: "queueRemoveItem"
                        // Names how many rows it removes, when it is several.
                        text: playlistContextMenu.actsOnSelection
                            ? I18n.i18ncp("@action:inmenu", "Remove %1 Track from Queue",
                                          "Remove %1 Tracks from Queue",
                                          root.controller.selectedIndices.length)
                            : I18n.i18nc("@action:inmenu", "Remove from Queue")
                        icon.name: "list-remove"
                        keyHint: I18n.i18nc("@info:shortcut key name", "Del")
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: {
                            if (playlistContextMenu.rowIndex < 0) {
                                return
                            }
                            if (playlistContextMenu.actsOnSelection) {
                                root.controller.removeSelectedTrack()
                            } else {
                                root.uiBridge.removeAt(playlistContextMenu.rowIndex)
                            }
                        }
                    }

                    MenuSeparator {}

                    // Last, as in Dolphin: of the row's track, or of every
                    // selected track when the row is one of several.
                    Components.AppMenuItem {
                        objectName: "queuePropertiesItem"
                        text: I18n.i18nc("@action:inmenu", "Properties")
                        icon.name: "document-properties"
                        enabled: playlistContextMenu.rowIndex >= 0
                        onTriggered: root.controller.showPropertiesForRow(playlistContextMenu.rowIndex)
                    }
                }
            }

            // First run, with no library folder: the window's one message.
            ColumnLayout {
                id: firstRunMessage
                objectName: "queueFirstRunMessage"
                visible: root.firstRun
                anchors.centerIn: parent
                width: Math.min(parent.width - 2 * Kirigami.Units.gridUnit,
                                Math.max(implicitWidth, Kirigami.Units.gridUnit * 20))
                spacing: Kirigami.Units.smallSpacing

                Kirigami.Icon {
                    objectName: "queueFirstRunIcon"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: Kirigami.Units.iconSizes.large
                    Layout.preferredHeight: Kirigami.Units.iconSizes.large
                    // The app icon's own 48 px drawing, built in.
                    source: "qrc:/icons/hicolor/48x48/apps/ferrous.svg"
                }

                Text {
                    objectName: "queueFirstRunTitle"
                    Layout.fillWidth: true
                    Layout.topMargin: Kirigami.Units.largeSpacing
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@info:placeholder", "Start with your music folder")
                    font.family: root.uiPalette.baseFont.family
                    font.pointSize: root.uiPalette.basePointSize * 15 / 13
                    font.weight: Font.DemiBold
                    color: root.uiPalette.text
                }

                Text {
                    objectName: "queueFirstRunExplanation"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@info:placeholder",
                        "Ferrous reads the tags and watches the folder, so new music appears on its own.\nYou can also drop audio files here.")
                    font: root.uiPalette.baseFont
                    color: root.uiPalette.textSecondary
                }

                Button {
                    objectName: "firstRunAddFolderButton"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: Kirigami.Units.largeSpacing
                    visible: root.addLibraryFolderAction !== null
                    action: root.addLibraryFolderAction
                    highlighted: true
                    // The desktop style draws the default button from this,
                    // as DialogButtons' primary one: `highlighted` alone
                    // drew it as any other.
                    Accessible.defaultButton: true
                }
            }

            // Library folders but nothing queued: what fills the queue, as
            // the first-run message says its first step. The same mark over
            // the same title and gap, so the two empty states read as one
            // family, and no button.
            // It keeps 24 px clear of the pane's sides, and its lines wrap
            // to that width.
            ColumnLayout {
                id: emptyQueueMessage
                objectName: "queueEmptyMessage"
                visible: root.libraryLoaded && root.uiBridge.queueLength === 0 && !root.firstRun
                anchors.centerIn: parent
                width: Math.max(0, Math.min(parent.width - 6 * Kirigami.Units.largeSpacing,
                                            Math.max(implicitWidth, Kirigami.Units.gridUnit * 20)))
                spacing: Kirigami.Units.smallSpacing

                Kirigami.Icon {
                    objectName: "queueEmptyIcon"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: Kirigami.Units.iconSizes.large
                    Layout.preferredHeight: Kirigami.Units.iconSizes.large
                    source: "qrc:/icons/hicolor/48x48/apps/ferrous.svg"
                }

                Text {
                    objectName: "queueEmptyLabel"
                    Layout.fillWidth: true
                    Layout.topMargin: Kirigami.Units.largeSpacing
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: I18n.i18nc("@info:placeholder", "The queue is empty")
                    font.family: root.uiPalette.baseFont.family
                    font.pointSize: root.uiPalette.basePointSize * 15 / 13
                    font.weight: Font.DemiBold
                    color: root.uiPalette.text
                }

                Text {
                    objectName: "queueEmptyExplanation"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    // The keyboard's way too: Enter plays the library's
                    // selection, as a double-click does. Two short
                    // sentences, a line each, as the first run's are, one
                    // for each way, so they wrap cleanly in a narrow queue
                    // at a large font (one long sentence left "here." alone
                    // on a line at 24 pt in a 1000 px window, and then the
                    // first broke between "press" and "Enter"). The first
                    // names what to use, a library item ("Double-click or
                    // press Enter to play." didn't say on what), and the
                    // second goes on from it.
                    text: I18n.i18nc("@info:placeholder",
                        "Drag a library item here to queue it.\nDouble-click it or press Enter to play it.")
                    font: root.uiPalette.baseFont
                    color: root.uiPalette.textSecondary
                }
            }

            Connections {
                target: root.uiBridge

                function onSnapshotChanged() {
                    if (root.uiBridge.profileLogsEnabled) {
                        const t0 = Date.now()
                        root.controller.handleSnapshotChanged(playlistView)
                        const ms = Date.now() - t0
                        if (ms >= 5)
                            console.warn("[qml-signal-profile] QueuePane.onSnapshotChanged ms=" + ms)
                    } else {
                        root.controller.handleSnapshotChanged(playlistView)
                    }
                }
                function onTrackIdentityChanged() {
                    if (root.uiBridge.profileLogsEnabled) {
                        const t0 = Date.now()
                        root.controller.handleSnapshotChanged(playlistView)
                        const ms = Date.now() - t0
                        if (ms >= 5)
                            console.warn("[qml-signal-profile] QueuePane.onTrackIdentityChanged ms=" + ms)
                    } else {
                        root.controller.handleSnapshotChanged(playlistView)
                    }
                }
            }

            // Queue rows, library rows and files all go where they are
            // dropped, which a line between the rows shows.
            DropArea {
                id: playlistDropArea
                objectName: "playlistDropArea"
                anchors.fill: parent
                property bool queueDropAccepted: false
                property int queueDropInsertIndex: -1
                property real queueDropIndicatorY: 0

                function acceptsDrop(drop) {
                    const src = drop.source
                    if (!src) {
                        return drop.hasUrls
                    }
                    return !!(src.draggableQueueItem || src.draggableLibraryItem)
                }

                // Rows sit from the view's origin on, which edits above a
                // scrolled view move, so a drop is placed in the rows'
                // own coordinates.
                function updateQueueDropIndicator(dropY) {
                    const rowHeight = playlistView.rowHeight
                    const content = playlistView.contentItem
                    const dropContentY = content.mapFromItem(playlistDropArea, 0, dropY).y
                    const insertIndex = root.controller.dropInsertIndex(
                        dropContentY - playlistView.originY, rowHeight)
                    queueDropInsertIndex = insertIndex

                    const contentLineY = playlistView.originY + insertIndex * rowHeight
                    const lineY = playlistDropArea.mapFromItem(content, 0, contentLineY).y
                    const top = playlistDropArea.mapFromItem(playlistView, 0, 0).y
                    // One pixel up, so the 2 px line straddles the
                    // boundary; inside the view at its ends.
                    queueDropIndicatorY = Math.max(top, Math.min(top + playlistView.height - 2, lineY - 1))
                }

                function finishDrop() {
                    queueDropAccepted = false
                    queueDropInsertIndex = -1
                }

                onEntered: function(drop) {
                    queueDropAccepted = acceptsDrop(drop)
                    if (queueDropAccepted) {
                        updateQueueDropIndicator(drop.y)
                    } else {
                        queueDropInsertIndex = -1
                    }
                }

                onPositionChanged: function(drop) {
                    if (queueDropAccepted) {
                        updateQueueDropIndicator(drop.y)
                    }
                }

                onExited: finishDrop()

                onDropped: function(drop) {
                    updateQueueDropIndicator(drop.y)
                    const insertIndex = queueDropInsertIndex
                    const src = drop.source
                    finishDrop()
                    if (!src) {
                        const externalPaths = root.droppedExternalPaths(drop)
                        if (externalPaths.length > 0) {
                            root.controller.dropExternalPaths(externalPaths, insertIndex)
                            drop.acceptProposedAction()
                        }
                        return
                    }
                    if (src.draggableQueueItem) {
                        root.controller.dropQueueRows(
                            src.queueRowIndex !== undefined ? src.queueRowIndex : -1, insertIndex)
                        drop.acceptProposedAction()
                        return
                    }
                    if (src.draggableLibraryItem) {
                        root.controller.dropLibraryRow(
                            root.libraryController,
                            { selectionKey: src.selectionKeyResolved || "" },
                            insertIndex)
                        drop.acceptProposedAction()
                    }
                }
            }

            // Where a drop lands: a 2 px line in the focus colour, centred
            // on the boundary between the rows, which ends where the focus
            // ring does.
            Rectangle {
                objectName: "queueDropIndicator"
                x: playlistView.x
                width: Math.max(0, playlistView.width - playlistView.rowStatesEnd)
                height: 2
                y: playlistDropArea.queueDropIndicatorY
                color: root.uiPalette.focusRing
                visible: playlistDropArea.containsDrag
                    && playlistDropArea.queueDropAccepted
                    && playlistDropArea.queueDropInsertIndex >= 0
            }
        }
    }

}
