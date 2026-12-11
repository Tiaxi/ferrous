// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../logic/ColorUtils.js" as ColorUtils

// The search palette's frame (#373), shared by global search and Find in
// Queue (#822): an 800 px palette under the transport and the panes'
// headers, over a dim that covers the whole window; wider with a larger
// font, as its text is (UiPalette.scaledSize). The field, then the
// palette's own rows in the body, then the keys for the selected row. A
// palette puts its results, rows and menus in the body (its children go
// there), and sets what the frame shows from them: searching, the rows,
// keyHints, bodyHeight.
Dialog {
    id: root
    required property var uiPalette
    required property var windowRoot
    // The transport: the palette opens under it, the seam after it and
    // the panes' headers below that. Without one, 32 px under the top of
    // the window.
    property Item anchorItem: null
    required property real snappyScrollFlickDeceleration
    required property real snappyScrollMaxFlickVelocity
    // How long the palette and the dim fade in and out: none when Plasma's
    // animations are off.
    property int fadeDuration: Kirigami.Units.shortDuration
    // What the names of the frame's parts start with, as "globalSearch" in
    // "globalSearchQueryField".
    property string namePrefix: ""
    property string fieldPlaceholderText: ""
    // Where the palette searches, as "Library", in the field's row: the
    // placeholder that said so goes as the query is typed.
    property string scopeText: ""
    property string fieldAccessibleName: ""
    // What the help button's popup says.
    property string helpText: ""

    // Set by the palette: whether a search runs for the query, and whether
    // it shows results or found none.
    property bool searching: false
    property bool resultsShown: false
    property bool noResults: false
    readonly property TextField queryField: field
    readonly property string queryText: field.text.trim()
    // The query the rows were found by, which they show their matches of
    // until the rows of a newer one replace them.
    property string resultsQuery: ""
    // What cuts a value where the matches of resultsQuery start and end:
    // the results' model, with highlightSegments(text, query).
    property var highlighter: null
    // Whether the playing track is paused, for the playing glyph of its row.
    property bool playbackPaused: false
    // The selected result's menu.
    property Menu resultMenu: null
    // The body, which holds the palette's children, and its height.
    readonly property Item body: bodyArea
    default property alias bodyData: bodyArea.data
    property real bodyHeight: 0
    // The {key, action} pairs of the footer (keyHintsWith).
    property var keyHints: []
    // The field's text changed, and a key was pressed in it.
    signal queryEdited()
    signal fieldKeyPressed(var event)

    // The clear glyph at rest. Breeze's is a solid shape of three times
    // the search and help glyphs' ink, so in their colour it was the
    // heaviest mark in the field's row: their colour nearly half way to
    // the view, and still 3:1 on it.
    readonly property color clearGlyphRest: root.uiPalette.readableOn(
        ColorUtils.mixColor(root.uiPalette.textSecondary, root.uiPalette.view, 0.45), [root.uiPalette.view], 3.1)
    // The amber of the playing glyph over a cover's scrim.
    readonly property color nowOnScrim: "#f2b035"
    // The palette's sizes at 1×: these with the default font, and taller
    // with a larger one, by its line.
    readonly property real fieldHeight: Math.max(44, Math.round(root.regularMetrics.height) + 20)
    readonly property real resultHeight: Math.max(32, Math.round(root.regularMetrics.height) + 12)
    // The footer's line of key hints, and the footer: 28 px, or as many
    // lines as the hints wrap to, 4 px apart and 4 px from the footer's
    // edges at 10 pt. The gaps grow with the font, as the text does:
    // fixed, the lines sat cramped against the palette's rounded bottom at
    // 24 pt.
    readonly property int footerPadding: root.uiPalette.scaledSize(4)
    readonly property real footerLineHeight: Math.round(root.smallMetrics.height) + root.footerPadding
    readonly property real footerHeight: root.footerHeightForLines(root.footerLayout.lines)
    function footerHeightForLines(lines) {
        return Math.max(28, lines * root.footerLineHeight + 2 * root.footerPadding)
    }
    // A group's heading over its results, as "Tracks": a line of the small
    // text, set on the heading's bottom 4 px over the first result.
    readonly property real headingHeight: Math.max(28, Math.round(root.smallMetrics.height) + 8)
    readonly property int headingBottomPadding: 4
    // The line under the no-results title.
    readonly property real hintHeight: Math.max(20, Math.round(root.smallMetrics.height) + 4)
    // Over the no-results message, and under it or the recent searches:
    // 8 px, scaled, as the rows' text is.
    readonly property real messageGap: root.uiPalette.scaledSize(8)
    // The footer's gaps: between a key and its action, half again a word
    // space, so "Ctrl+Enter Add to Queue" reads as a key and an action, not
    // as one phrase; between pairs three times that, so the pairs read
    // apart (they were 4 px, a word space, and 22 px). 6 and 18 px at
    // 10 pt; they grow with the font. Where the pairs would wrap, the gap
    // between them closes to twice the key's first (layOutHints).
    readonly property real hintKeyGap: Math.max(Kirigami.Units.mediumSpacing,
                                                Math.round(1.5 * root.smallSpaceMetrics.advanceWidth))
    readonly property real hintPairGap: 3 * root.hintKeyGap
    // The palette's 1 px border, all round. Its content lies inside it, so
    // the rows' tints and the seams end at the border rather than paint
    // over it (they bit notches out of the outline at either side).
    readonly property int frameBorder: 1
    // 16 px from the palette's edge, the border's pixel among them: the
    // content's own coordinates start inside the border.
    readonly property real sideInset: 16 - root.frameBorder
    // The glyphs, the lead and the field's buttons are sized for the
    // default font and grow with a larger one, as the transport's do
    // (UiPalette.scaledSize): the glyphs 16 px, the playing glyph 12 px,
    // the lead (a cover or a glyph's room) 24 px, and the clear and help
    // buttons 28 px. The lead keeps 4 px clear of its row's edges, and the
    // buttons 8 px of the field's. All are even, so a glyph centres on
    // whole pixels in its button and over a cover.
    readonly property int glyphSize: 2 * Math.round(root.uiPalette.toolIconSize / 2)
    readonly property int nowGlyphSize: 2 * Math.round(root.uiPalette.scaledSize(12) / 2)
    readonly property int leadSize: 2 * Math.floor(Math.min(root.uiPalette.scaledSize(24), root.resultHeight - 8) / 2)
    // A thumbnail's corners, by the library's rule (LibraryPane's
    // thumbnailRadius): 2 px at 24 px, rounder as the lead grows, so a
    // large font's covers match the library's behind the palette.
    readonly property int thumbnailRadius: Math.max(2, Math.round(root.leadSize / 10))
    readonly property int fieldButtonSize: 2 * Math.floor(Math.min(root.uiPalette.scaledSize(28), root.fieldHeight - 16) / 2)
    readonly property real columnGap: 12
    // The lead column, where the rows' covers and glyphs are; the title
    // 12 px after it. A palette whose rows have a column before the lead,
    // as Find in Queue's places, may move it right.
    property real leadX: root.sideInset
    readonly property real titleX: root.leadX + root.leadSize + root.columnGap
    // The frame's own lead and text axis, the same in every palette
    // whatever its rows put before their lead: the field's search glyph,
    // the query, the no-results message and the footer's keys. Find in
    // Queue's started 29 px right of global search's, after the rows'
    // places, also with no rows to explain the indent.
    readonly property real frameLeadX: root.sideInset
    readonly property real frameTextX: root.frameLeadX + root.leadSize + root.columnGap
    // A track's length at the right: 44 px, or as wide as "00:00" in its
    // font, and 12 px clear of the context. Of the room left beside it the
    // title takes up to 380 px and the context the rest: in the 800 px
    // palette, 276 px. The title grows past 300 px only into room the
    // context can spare over those 276, and takes at most 60 % in a
    // narrower palette. All follow the font, as the palette's width does,
    // and the three never meet.
    readonly property real lengthWidth: Math.max(44, Math.ceil(root.lengthMetrics.advanceWidth))
    // The room for the title, the gap and the context, beside a length.
    readonly property real columnRoom: root.availableWidth - root.sideInset - Kirigami.Units.largeSpacing
        - root.lengthWidth - 2 * root.columnGap - root.titleX
    readonly property real fixedTitleWidth: {
        const room = root.columnRoom
        const least = Math.min(root.uiPalette.scaledSize(300), Math.round(room * 0.6))
        const spared = room - root.uiPalette.scaledSize(276)
        return Math.max(0, Math.min(root.uiPalette.scaledSize(380), Math.max(least, spared)))
    }
    // Measure only the first page of whole results, above the tallest
    // footer of a result's keys. A shorter footer while typing or changing
    // selection must not let another row move the columns.
    readonly property real measuredRoom: Math.min(root.maximumBodyHeight,
        (root.parent ? root.parent.height : 600) - root.paletteTop - 32 - 2 * root.frameBorder - root.fieldHeight - 2
            - root.leastFooterHeight)
    // The widest title and context as drawn whole, the context measured
    // against a track's room beside its length. -1 until there are results.
    property real titleNeed: -1
    property real contextNeed: -1
    // Where the rows split between their title and their context: the
    // fixed split while both fit it, or else by what they hold, the title
    // never under its floor, half its share of the fixed split. Titles
    // that fit their share stay whole, and give the context the rest of
    // it down to the floor (at 24 pt, an album was cut beside titles with
    // room to spare); one very long context no longer packs the titles
    // against it. A longer title takes the room the contexts leave (it was
    // cut with some 90 px of the context's column empty): all it needs
    // where both fit, or else all the contexts don't need down to the
    // floor; where the contexts need more still, they split the room by
    // their needs, the title between its floor and its share, so neither
    // starves and contexts that fit the fixed split still do. The same
    // for every row of a set, so the contexts start on one axis.
    readonly property real titleWidth: root.splitColumns(root.columnRoom, root.fixedTitleWidth,
                                                         root.titleNeed, root.contextNeed)
    function splitColumns(room, fixed, titleNeed, contextNeed) {
        if (titleNeed < 0 || contextNeed < 0 || room <= 0) return fixed
        const floor = fixed / 2
        if (titleNeed <= fixed) return Math.round(Math.max(floor, titleNeed, Math.min(room - contextNeed, fixed)))
        if (titleNeed + contextNeed <= room) return Math.round(titleNeed)
        if (contextNeed <= room - floor) return Math.round(room - contextNeed)
        const byNeed = room * titleNeed / (titleNeed + contextNeed)
        return Math.round(Math.max(floor, Math.min(fixed, byNeed)))
    }
    readonly property real contextX: root.titleX + root.titleWidth + root.columnGap
    // Where the palette's top is: set when it opens, and kept while it is
    // open, so typing never moves the field. 32 px under the transport,
    // and clear of the panes' headers under it, which are a row tall, as
    // they grow with a larger font (32 px cut through them at 24 pt);
    // higher where the window is too short to show five results there
    // (at a large font in a small window it showed three), as far as the
    // field, five results with what else the palette shows over them
    // (leastBodyHeight) and its footer for a result (leastFooterHeight)
    // then fit above the window's 32 px bottom margin, but at least 8 px
    // under the menu bar.
    property real paletteTop: 32
    readonly property int leastResultRows: 5
    property real leastBodyHeight: root.leastResultRows * root.resultHeight
    property real leastFooterHeight: root.footerHeight
    function updatePlacement() {
        const windowItem = root.parent
        if (!windowItem) {
            root.paletteTop = 32
            return
        }
        const underHeaders = Math.max(32, root.uiPalette.rowHeight + root.uiPalette.scaledSize(6))
        const underTransport = root.anchorItem
            ? Math.round(root.anchorItem.mapToItem(windowItem, 0, root.anchorItem.height).y) + 1 + underHeaders
            : 32
        const leastHeight = root.fieldHeight + 1 + root.leastBodyHeight + 1 + root.leastFooterHeight
            + 2 * root.frameBorder
        const menuBar = root.windowRoot && root.windowRoot.menuBar && root.windowRoot.menuBar.visible
            ? root.windowRoot.menuBar : null
        const highest = (menuBar ? Math.ceil(menuBar.mapToItem(windowItem, 0, menuBar.height).y) : 0) + 8
        root.paletteTop = Math.max(highest, Math.min(underTransport, Math.floor(windowItem.height - 32 - leastHeight)))
    }
    // Whether the rows shown are the results of the query as typed: not
    // while a search for a newer query runs, which they still stand for
    // until its rows replace them. A palette whose rows can match while it
    // searches, as global search's while a section expands, says so.
    property bool rowsMatchQuery: !root.searching
    // The selection is the inactive one while a result's menu is open,
    // which has the keys then, as the library's and the queue's is while
    // theirs is, until the menu has closed.
    readonly property bool selectionActive: !root.resultMenu || !root.resultMenu.visible
    // A result's selection is also the inactive one while the rows are an
    // older query's, as the field already reads the new one: the active
    // tint said Enter acted on a row of a query no longer typed, where
    // Enter waits for the new rows. At once both ways, as the rows' text
    // and covers stay as they are.
    readonly property bool resultSelectionActive: root.selectionActive && root.rowsMatchQuery

    // Closed from when its fade out starts. Qt holds back the window's
    // shortcuts, Ctrl+Z among them, while a popup that is modal or closes
    // on Escape is still shown, so a closing palette is neither (#617).
    readonly property bool closing: exitFade.running
    modal: !root.closing
    // A press outside closes it on the dim.
    closePolicy: root.closing ? Popup.NoAutoClose : Popup.CloseOnEscape
    // Qt drops its dim at once when modal changes, so the palette draws its
    // own, under its background.
    dim: false
    focus: true
    parent: Overlay.overlay
    // Placed by x and y, not centred as the style's dialogs are; kept
    // inside the window.
    anchors.centerIn: undefined
    margins: 0
    // The content inside the border.
    padding: root.frameBorder
    topPadding: root.frameBorder
    bottomPadding: root.frameBorder
    leftPadding: root.frameBorder
    rightPadding: root.frameBorder
    // 800 px with the default font, wider with a larger one so its columns
    // keep their measure, but at most 84 % of the window, or 968 px where
    // that is less, and 16 px clear of the window's sides: at 24 pt it
    // took 98 % of a 1600 px window, and an empty field or a message ran
    // from edge to edge. The same width whatever the query shows, so the
    // field and its buttons stay put as results come and go.
    readonly property int designWidth: root.uiPalette.scaledSize(800)
    readonly property real windowWidth: root.parent ? root.parent.width : root.designWidth
    width: Math.min(root.designWidth, Math.max(968, Math.round(0.84 * root.windowWidth)), root.windowWidth - 2 * 16)
    height: Math.min(contentColumn.implicitHeight + 2 * root.frameBorder, root.maximumHeight)
    // At most 16 result rows tall, as a palette rather than a page (and
    // as many rows as a query has to bind as it changes), and 32 px clear
    // of the window's bottom.
    readonly property real maximumBodyHeight: 16 * root.resultHeight
    readonly property real maximumHeight: Math.max(root.fieldHeight + root.footerHeight + 2 + 2 * root.frameBorder,
        Math.min(root.fieldHeight + 1 + root.maximumBodyHeight + 1 + root.footerHeight + 2 * root.frameBorder,
                 (root.parent ? root.parent.height : 600) - root.paletteTop - 32))
    // The room the body has for whole rows.
    readonly property real bodyRoom: root.maximumHeight - 2 * root.frameBorder - root.fieldHeight - 2 - root.footerHeight
    x: Math.round(((root.parent ? root.parent.width : root.width) - root.width) / 2)
    y: Math.round(root.paletteTop)
    header: null
    footer: null
    onAboutToShow: root.updatePlacement()

    background: Kirigami.ShadowedRectangle {
        objectName: root.namePrefix + "Background"
        color: root.uiPalette.view
        radius: 6
        // The seam where two regions meet, all round: it parts the palette
        // from the dimmed window, which on dark is nearly its colour.
        border.width: 1
        border.color: root.uiPalette.seam
        shadow.xOffset: 0
        shadow.yOffset: 4
        shadow.size: 8
        shadow.color: Qt.rgba(0, 0, 0, 0.3)

        // The dim over the whole window, the pane too, under the palette and
        // fading with it. While the palette is open, the window under it
        // takes no hover or presses, as under a modal popup's dim, and a
        // press outside the palette closes it.
        Rectangle {
            objectName: root.namePrefix + "Dim"
            z: -1
            x: -root.x
            y: -root.y
            width: root.parent ? root.parent.width : 0
            height: root.parent ? root.parent.height : 0
            color: root.uiPalette.dim

            MouseArea {
                anchors.fill: parent
                enabled: !root.closing
                acceptedButtons: Qt.AllButtons
                hoverEnabled: true
                cursorShape: Qt.ArrowCursor
                onPressed: function(mouse) {
                    // A press on the palette is the palette's.
                    const point = mapToItem(root.background, mouse.x, mouse.y)
                    mouse.accepted = !root.background.contains(point)
                    if (mouse.accepted) {
                        root.reject()
                    }
                }
            }
        }
    }

    enter: Transition {
        NumberAnimation {
            property: "opacity"; from: 0; to: 1
            duration: root.fadeDuration; easing.type: Easing.OutCubic
        }
    }
    exit: Transition {
        id: exitFade
        NumberAnimation {
            property: "opacity"; from: 1; to: 0
            duration: root.fadeDuration; easing.type: Easing.OutCubic
        }
    }

    function focusQueryField(selectAll) {
        field.forceActiveFocus()
        if (selectAll) field.selectAll()
        else field.cursorPosition = field.text.length
    }

    // `value` cut where the matches of the results' query start and end.
    function querySegments(value) {
        const text = String(value || "")
        return root.highlighter && root.highlighter.highlightSegments
            ? root.highlighter.highlightSegments(text, root.resultsQuery)
            : [{ text: text, match: false }]
    }
    // Whether `value` has a match of the results' query, from its segments.
    function queryMatches(value) {
        return !!value && root.querySegments(value).some(function(segment) { return segment.match })
    }
    readonly property string contextSeparator: " · "
    // The title of a result in up to five runs, the matches semibold: the
    // text of each, where it starts, how wide it may be and whether that
    // cuts it. A run that does not fit is elided and the runs after it are
    // left out.
    readonly property int maxTitleRuns: 5
    function titleRuns(label, allEmphasized) {
        const text = String(label || "")
        const segments = allEmphasized ? [{ text: text, match: true }] : root.querySegments(text)
        return root.layOutRuns(segments, root.maxTitleRuns, root.titleWidth, root.regularMetrics, root.semiboldMetrics)
    }
    // Why a row was found when its title has no match, the rule of both
    // palettes: a result's semibold matches are in its title, and its
    // context, such as the artist an album was found by, stays whole and
    // regular; without a match in the title (nor a playing track's, whose
    // title is all semibold), the matches in its context are semibold.
    // `parts`, the context's parts, in runs (maxContextRuns of them): the
    // matches in the row's primary ink, the rest in its secondary
    // (SearchPaletteContextRun), so the reason shows at a glance and the
    // titles keep their size and their own matches; the first `counted` parts are
    // counted, not searched, so they are no match. [] where nothing in
    // them matches: the context is then one text. The last run drawn takes
    // the rest of `room`, so the context's column ends where a whole
    // context's does.
    readonly property int maxContextRuns: 5
    // The context's parts cut where the matches start and end, or [] where
    // nothing in them matches.
    function contextMatchSegments(parts, counted) {
        let segments = []
        let matched = false
        // Text next to text joins one run.
        const add = function(text, match) {
            if (text.length === 0) return
            const last = segments.length > 0 ? segments[segments.length - 1] : null
            if (last && !last.match && !match) {
                last.text += text
            } else {
                segments.push({ text: text, match: match })
            }
            matched = matched || match
        }
        parts.forEach(function(part, index) {
            if (index > 0) add(root.contextSeparator, false)
            if (index < counted) {
                add(part, false)
                return
            }
            root.querySegments(part).forEach(function(segment) { add(String(segment.text), !!segment.match) })
        })
        return matched ? segments : []
    }
    function contextMatchRuns(parts, counted, room) {
        const segments = root.contextMatchSegments(parts, counted)
        if (segments.length === 0) return []
        const runs = root.layOutRuns(segments, root.maxContextRuns, room, root.smallMetrics, root.smallSemiboldMetrics)
        for (let i = runs.length - 1; i >= 0; --i) {
            if (runs[i].width > 0) {
                runs[i].width = Math.max(0, room - runs[i].x)
                break
            }
        }
        return runs
    }
    // How wide a title (`label`) and a context (`parts`, the first
    // `counted` of them counted) are drawn whole, in whole pixels: their
    // matches semibold, the context's only where `contextMatches`, as the
    // rows draw them (titleRuns, contextMatchRuns).
    function titleNeedOf(label) {
        return root.runsEnd(root.layOutRuns(root.querySegments(String(label || "")), root.maxTitleRuns, Infinity,
                                            root.regularMetrics, root.semiboldMetrics))
    }
    function contextNeedOf(parts, counted, contextMatches) {
        const segments = contextMatches ? root.contextMatchSegments(parts, counted) : []
        if (segments.length === 0) return Math.ceil(root.smallMetrics.advanceWidth(parts.join(root.contextSeparator)))
        return root.runsEnd(root.layOutRuns(segments, root.maxContextRuns, Infinity, root.smallMetrics,
                                            root.smallSemiboldMetrics))
    }
    function runsEnd(runs) {
        return runs.length > 0 ? Math.ceil(runs[runs.length - 1].x + runs[runs.length - 1].width) : 0
    }
    // `segments` as at most `maxRuns` runs side by side in `room`: matches
    // past the last run but one stay regular in the last.
    function layOutRuns(segments, maxRuns, room, regular, semibold) {
        if (segments.length > maxRuns) {
            const tail = segments.slice(maxRuns - 1).map(function(segment) { return segment.text }).join("")
            segments = segments.slice(0, maxRuns - 1).concat([{ text: tail, match: false }])
        }
        let runs = []
        let x = 0
        for (let i = 0; i < segments.length; ++i) {
            const metrics = segments[i].match ? semibold : regular
            const advance = metrics.advanceWidth(segments[i].text)
            runs.push({ text: segments[i].text, match: !!segments[i].match, x: Math.round(x),
                        width: Math.min(advance, Math.max(0, room - x)), cut: x + advance > room + 0.5 })
            x += advance
        }
        return runs
    }
    readonly property FontMetrics regularMetrics: FontMetrics {
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize
    }
    readonly property FontMetrics semiboldMetrics: FontMetrics {
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.basePointSize
        font.weight: Font.DemiBold
    }
    readonly property FontMetrics smallMetrics: FontMetrics {
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
    }
    readonly property FontMetrics smallSemiboldMetrics: FontMetrics {
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.weight: Font.DemiBold
    }
    // A word space in the footer's font, for its gaps: a binding sees the
    // font change through this width, not through a FontMetrics call.
    readonly property TextMetrics smallSpaceMetrics: TextMetrics {
        text: " "
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
    }
    readonly property TextMetrics lengthMetrics: TextMetrics {
        text: "00:00"
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.features: root.uiPalette.tabularFigures
    }

    // The footer's pairs: `pairs`, what Enter, Ctrl+Enter, Shift+Enter and
    // Alt+Enter do for the selected row ({key, action}, and the action's
    // other texts in `actions` where it has more than one), with Esc last,
    // always: it closes the palette in every state, at every width.
    function keyHintsWith(pairs) {
        const close = { key: I18n.i18nc("@info:shortcut key name", "Esc"), action: I18n.i18nc("@info:shortcut action", "Close"),
                        trailing: true }
        return pairs.concat([close])
    }
    // A pair's width: its key, the gap, and its action at the widest of its
    // texts.
    function hintPairWidth(hint) {
        return Math.ceil(root.smallMetrics.advanceWidth(hint.key)) + root.hintKeyGap + root.hintActionWidth(hint)
    }
    // A pair's action: as wide as its text, or as `actions`, the widest of
    // the texts it takes, given. A pair whose action changes with the
    // selected row (Play Track or Play Album) holds its widest, so the pairs
    // after it stay put as the selection moves; the last of the row's group
    // on one line has its own width, as nothing after it moves (Play Next
    // or Remove from Play Next: holding the wider left a gap as wide as a
    // pair in the footer of every unmarked row).
    function hintActionWidth(hint) {
        // The bindings that measure the hints follow the font:
        // advanceWidth() is a function, which they cannot follow.
        root.smallMetrics.font
        const texts = (hint.actions || []).concat([hint.action])
        return Math.max.apply(null, texts.map(function(text) {
            return Math.ceil(root.smallMetrics.advanceWidth(text))
        }))
    }
    // Where the footer's trailing group ends: at the side inset, or where a
    // palette's rows end their text, as before a scrollbar's lane.
    property real footerRightInset: root.sideInset
    readonly property real footerHintsWidth: root.availableWidth - root.frameTextX - root.footerRightInset
    // Where `hints` go in the footer: {gap, lines, places}, a place for each
    // pair, in order, with its {hint, x, line, actionWidth}, x from the
    // frame's text axis. On one line, two groups: what acts on the row from
    // the axis, and the pairs marked `trailing` (Alt+Enter, which leaves the
    // palette, and Esc) ending at the footer's end. Where they don't fit
    // with the pair gap, the gap closes, to twice the key's at least,
    // before any pair wraps, on one line or on several. Where they don't
    // fit one line with that either, Esc stays at the end of the first
    // line, and the other pairs go in a grid under one another in reading
    // order, in as many columns as fit (gridHints); where two columns
    // don't fit, as with a long translation, the row's pairs run on from
    // the axis, those that don't fit a line going whole to the next, and
    // the other trailing pairs end the last line (wrapHints). Esc moved
    // from line to line, and was left out to keep one line, with the
    // width and the state; wrapped as a run, the pairs started each line
    // at another place, and Alt+Enter stood alone under Esc.
    function layOutHints(hints) {
        const room = root.footerHintsWidth
        const widths = hints.map(function(hint) { return root.hintPairWidth(hint) })
        const total = widths.reduce(function(sum, width) { return sum + width }, 0)
        const gaps = Math.max(0, hints.length - 1)
        const fittingGap = gaps > 0 ? Math.floor((room - total) / gaps) : root.hintPairGap
        const least = 2 * root.hintKeyGap
        let places = []
        if (total <= room && fittingGap >= least) {
            const gap = Math.min(root.hintPairGap, fittingGap)
            const leading = hints.filter(function(hint) { return !hint.trailing })
            const trailing = hints.filter(function(hint) { return !!hint.trailing })
            let x = 0
            leading.forEach(function(hint, index) {
                const own = index === leading.length - 1
                const actionWidth = root.hintActionWidth(own ? { action: hint.action } : hint)
                places.push({ hint: hint, x: x, line: 0, actionWidth: actionWidth })
                x += Math.ceil(root.smallMetrics.advanceWidth(hint.key)) + root.hintKeyGap + actionWidth + gap
            })
            let end = room
            let trailingPlaces = []
            for (let i = trailing.length - 1; i >= 0; --i) {
                const hint = trailing[i]
                const actionWidth = root.hintActionWidth(i === 0 ? { action: hint.action } : hint)
                const start = end - Math.ceil(root.smallMetrics.advanceWidth(hint.key)) - root.hintKeyGap - actionWidth
                trailingPlaces.unshift({ hint: hint, x: start, line: 0, actionWidth: actionWidth })
                end = start - gap
            }
            return { gap: gap, lines: hints.length > 0 ? 1 : 0, places: places.concat(trailingPlaces) }
        }
        const grid = root.gridHints(hints, widths)
        if (grid) return grid
        // Wrapped, the pairs keep the lines they have with the tightest
        // gap, so none goes to the next line while it fits its own with
        // that, with the widest gap that keeps them there, the same on
        // every line.
        const tightest = root.wrapHints(hints, widths, least)
        for (let gap = root.hintPairGap; gap > least; --gap) {
            const wrapped = root.wrapHints(hints, widths, gap)
            if (wrapped.places.every(function(place, i) { return place.line === tightest.places[i].line })) {
                return wrapped
            }
        }
        return tightest
    }
    // `hints` on lines with Esc, the last, at the end of the first, and
    // the other pairs in columns from the axis, in reading order, each
    // column as wide as its widest pair, so the pairs under one another
    // start at one edge, with the pair gap between columns and before Esc
    // (the first line's pairs end clear of it, the others' at the footer's
    // end): as few lines as fit, and of the columns that take that many
    // lines the fewest, so the lines hold even shares (in three columns,
    // four pairs left Alt+Enter alone on a second line). Null where two
    // columns don't fit.
    function gridHints(hints, widths) {
        const room = root.footerHintsWidth
        const gap = root.hintPairGap
        const last = hints.length - 1
        const count = last
        const columnXsFor = function(columns) {
            let columnWidths = []
            for (let i = 0; i < count; ++i) {
                const column = i % columns
                columnWidths[column] = Math.max(columnWidths[column] || 0, widths[i])
            }
            let columnXs = []
            let x = 0
            columnWidths.forEach(function(width, column) {
                columnXs[column] = x
                x += width + gap
            })
            for (let i = 0; i < count; ++i) {
                const end = i < columns ? room - widths[last] - gap : room
                if (columnXs[i % columns] + widths[i] > end) return null
            }
            return columnXs
        }
        let best = null
        for (let columns = 2; columns < count; ++columns) {
            const columnXs = columnXsFor(columns)
            if (columnXs && (!best || Math.ceil(count / columns) < Math.ceil(count / best.columns))) {
                best = { columns: columns, columnXs: columnXs }
            }
        }
        if (!best) return null
        let places = hints.map(function(hint, i) {
            return { hint: hint, x: best.columnXs[i % best.columns], line: Math.floor(i / best.columns),
                     actionWidth: root.hintActionWidth(hint) }
        })
        places[last].x = room - widths[last]
        places[last].line = 0
        return { gap: gap, lines: Math.ceil(count / best.columns), places: places }
    }
    // `hints` on lines with `gap` between pairs: Esc at the end of the
    // first line; the row's pairs from the axis, each line holding the
    // whole pairs that fit it; the other trailing pairs together at the end
    // of the row's last line where they fit there, or else of the line
    // under it.
    function wrapHints(hints, widths, gap) {
        const room = root.footerHintsWidth
        const last = hints.length - 1
        let places = hints.map(function(hint) { return { hint: hint, x: 0, line: 0, actionWidth: root.hintActionWidth(hint) } })
        places[last].x = Math.max(0, room - widths[last])
        let x = 0
        let line = 0
        let lineEnd = room - widths[last] - gap
        let trailing = []
        for (let i = 0; i < last; ++i) {
            if (hints[i].trailing) {
                trailing.push(i)
                continue
            }
            if (x + widths[i] > lineEnd && (x > 0 || line === 0)) {
                line += 1
                x = 0
                lineEnd = room
            }
            places[i].x = x
            places[i].line = line
            x += widths[i] + gap
        }
        if (trailing.length > 0) {
            const runWidth = trailing.reduce(function(sum, i) { return sum + widths[i] }, 0) + (trailing.length - 1) * gap
            if (line === 0 || x + runWidth > room) line += 1
            let start = Math.max(0, room - runWidth)
            trailing.forEach(function(i) {
                places[i].x = start
                places[i].line = line
                start += widths[i] + gap
            })
        }
        return { gap: gap, lines: line + 1, places: places }
    }
    function footerHeightFor(hints) {
        return root.footerHeightForLines(root.layOutHints(hints).lines)
    }
    readonly property var footerLayout: root.layOutHints(root.keyHints)
    readonly property bool footerOneLine: root.footerLayout.lines <= 1
    // The gap between pairs that follow each other in a line.
    readonly property real footerPairGap: root.footerLayout.gap

    contentItem: Item {
        id: contentColumn
        implicitWidth: root.designWidth
        implicitHeight: root.fieldHeight + 1 + bodyArea.implicitHeight + 1 + root.footerHeight

        // The field: a search glyph, the query, and the clear and help
        // buttons.
        Item {
            id: fieldRow
            width: parent.width
            height: root.fieldHeight

            // Centred on the frame's lead column, on one axis with global
            // search's covers and glyphs.
            Kirigami.Icon {
                objectName: root.namePrefix + "FieldIcon"
                x: root.frameLeadX + (root.leadSize - width) / 2
                y: Math.round((parent.height - height) / 2)
                width: root.glyphSize
                height: root.glyphSize
                source: "search"
                isMask: true
                roundToIconSize: false
                color: root.uiPalette.textSecondary
            }
            // Up to the clear button's place, which it keeps while the
            // field is empty, so the field never moves as the button comes
            // and goes.
            TextField {
                id: field
                objectName: root.namePrefix + "QueryField"
                x: root.frameTextX
                width: Math.max(0, clearButton.x - 4 - x)
                height: parent.height
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                verticalAlignment: TextInput.AlignVCenter
                background: null
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.basePointSize
                color: root.uiPalette.text
                // The app's fields' placeholder colour: the secondary text's
                // read on light almost as dark as a query typed.
                placeholderTextColor: root.uiPalette.placeholderText
                placeholderText: root.fieldPlaceholderText
                Accessible.name: root.fieldAccessibleName
                onTextChanged: root.queryEdited()
                Keys.onPressed: function(event) { root.fieldKeyPressed(event) }
            }
            // Where the palette searches, on the query's baseline, 8 px
            // before the help button it pairs with, with the clear button's
            // place before it: it stays put as typing starts and stops, and
            // an empty field leaves no gap between the two (the clear
            // button's place between them was a 40 px hole). Regular, in
            // the small secondary text, as a label rather than a control:
            // semibold, it read as a button or a scope to dismiss.
            Text {
                id: scopeLabel
                objectName: root.namePrefix + "Scope"
                visible: text.length > 0
                x: Math.round(helpButton.x - root.uiPalette.scaledSize(8) - width)
                y: Math.round(field.y + field.baselineOffset - baselineOffset)
                textFormat: Text.PlainText
                text: root.scopeText
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.smallPointSize
                color: root.uiPalette.textSecondary
                // The field's accessible name says what it searches.
                Accessible.ignored: true
            }
            ToolButton {
                id: clearButton
                objectName: root.namePrefix + "ClearButton"
                // After the query it clears, and 12 px clear of the scope
                // and its help, so it goes with the query (6 px from the
                // scope, the three ran together).
                x: (scopeLabel.visible ? scopeLabel.x - root.uiPalette.scaledSize(12) : helpButton.x) - width
                y: Math.round((parent.height - height) / 2)
                width: root.fieldButtonSize
                height: root.fieldButtonSize
                visible: field.text.length > 0
                display: AbstractButton.IconOnly
                icon.name: "edit-clear"
                icon.width: root.glyphSize
                icon.height: root.glyphSize
                // As the other glyphs under the pointer or with the focus.
                property color glyphColor: clearButton.hovered || clearButton.visualFocus
                    ? root.uiPalette.textSecondary : root.clearGlyphRest
                icon.color: clearButton.glyphColor

                Behavior on glyphColor {
                    enabled: Kirigami.Units.shortDuration > 0
                    ColorAnimation {
                        duration: Kirigami.Units.shortDuration
                        easing.type: Easing.OutCubic
                    }
                }
                text: I18n.i18nc("@action:button clear the search field", "Clear")
                Accessible.name: text
                ToolTip.visible: hovered || visualFocus
                ToolTip.delay: Kirigami.Units.toolTipDelay
                ToolTip.text: text
                onClicked: {
                    field.clear()
                    root.focusQueryField(false)
                }
            }
            ToolButton {
                id: helpButton
                objectName: root.namePrefix + "HelpButton"
                // 8 px from the palette's edge.
                x: parent.width - (8 - root.frameBorder) - width
                y: Math.round((parent.height - height) / 2)
                width: root.fieldButtonSize
                height: root.fieldButtonSize
                display: AbstractButton.IconOnly
                icon.name: "question"
                icon.width: root.glyphSize
                icon.height: root.glyphSize
                icon.color: root.uiPalette.textSecondary
                text: I18n.i18nc("@action:button", "Search Syntax and Keys")
                Accessible.name: text
                ToolTip.visible: hovered || visualFocus
                ToolTip.delay: Kirigami.Units.toolTipDelay
                ToolTip.text: text
                onClicked: searchHelp.open()
            }
        }
        Rectangle {
            objectName: root.namePrefix + "FieldSeam"
            y: root.fieldHeight
            width: parent.width
            height: 1
            color: root.uiPalette.seam
        }

        // The palette's results, or its rows and messages without them.
        Item {
            id: bodyArea
            objectName: root.namePrefix + "Body"
            y: root.fieldHeight + 1
            width: parent.width
            height: Math.max(0, contentColumn.height - y - 1 - root.footerHeight)
            clip: true
            implicitHeight: root.bodyHeight
        }

        // The keys for the selected row.
        // Not when the footer meets the field's seam.
        Rectangle {
            objectName: root.namePrefix + "FooterHairline"
            visible: bodyArea.height > 0
            y: footerBar.y - 1
            width: parent.width
            height: 1
            color: root.uiPalette.hairline
        }
        Item {
            id: footerBar
            objectName: root.namePrefix + "Footer"
            y: parent.height - height
            width: parent.width
            height: root.footerHeight
            // The pairs where layOutHints puts them, from the frame's
            // text axis, their lines centred in the footer.
            Item {
                id: footerHints
                objectName: root.namePrefix + "FooterHints"
                x: root.frameTextX
                y: Math.round((parent.height - height) / 2)
                width: root.footerHintsWidth
                height: root.footerLayout.lines * root.footerLineHeight
                Repeater {
                    model: root.footerLayout.places
                    delegate: KeyHintPair {}
                }
            }
        }

        Popup {
            id: searchHelp
            objectName: root.namePrefix + "Help"
            focus: true
            width: Math.min(root.uiPalette.scaledSize(480), root.availableWidth - 2 * root.sideInset)
            x: root.availableWidth - width - (8 - root.frameBorder)
            y: root.fieldHeight
            padding: 12
            contentItem: Label {
                textFormat: Text.PlainText
                text: root.helpText
                wrapMode: Text.Wrap
            }
        }
    }

    // A pair of the footer, where layOutHints placed it: its key, and what
    // it does in the secondary text.
    component KeyHintPair: Row {
        required property var modelData
        objectName: root.namePrefix + "KeyHint"
        readonly property string keyText: modelData.hint.key
        readonly property string actionText: modelData.hint.action
        x: modelData.x
        y: modelData.line * root.footerLineHeight
        height: root.footerLineHeight
        spacing: root.hintKeyGap
        Text {
            objectName: root.namePrefix + "KeyHintKey"
            // Whole pixels, as layOutHints counts them, so the trailing
            // pairs end where the rows' text does.
            width: Math.ceil(implicitWidth)
            height: parent.height
            verticalAlignment: Text.AlignVCenter
            textFormat: Text.PlainText
            text: parent.keyText
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.uiPalette.smallPointSize
            color: root.uiPalette.text
        }
        Text {
            objectName: root.namePrefix + "KeyHintAction"
            width: parent.modelData.actionWidth
            height: parent.height
            verticalAlignment: Text.AlignVCenter
            textFormat: Text.PlainText
            text: parent.actionText
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.uiPalette.smallPointSize
            color: root.uiPalette.textSecondary
        }
    }
}
