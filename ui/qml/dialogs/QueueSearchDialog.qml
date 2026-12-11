// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components

// Find in Queue (#814), in global search's frame
// (Components.SearchPalette), for the queue alone. The results are queue
// rows in queue order, each with its place in the queue; Enter plays the
// row without replacing the queue, Shift+Enter (or Ctrl+Enter) marks it to
// play next, as in the library and global search, and Alt+Enter shows it
// in the queue. The queue's selection and scroll stay
// as they are until one of them acts.
Components.SearchPalette {
    id: root
    objectName: "queueSearchDialog"
    namePrefix: "queueSearch"
    required property var uiBridge
    // Selects queue row `row` in the queue and shows it there, with the
    // keyboard on the queue.
    required property var showQueueRow
    // Gives the queue the keyboard, once the palette has closed and given
    // back the focus it took.
    property var focusQueue: function() {}
    // Opens Properties for a request of the PropertiesController's.
    property var openProperties: function(request) {}
    // Whether the queue takes the keyboard as the palette closes.
    property bool focusQueueOnClose: false

    readonly property var resultsModel: root.uiBridge.queueSearchModel || null
    searching: !!root.uiBridge.queueSearchBusy
    readonly property int rowCount: root.resultsModel ? (root.resultsModel.count || 0) : 0
    // The query the rows answer: nothing was found for it where there are
    // none. The message that says so stays while a newer query's search
    // runs, as rows do, and names that query once its results arrive
    // (#1039).
    readonly property string foundQuery: root.uiBridge.queueSearchResultsQuery || ""
    resultsShown: root.queryText.length > 0 && root.rowCount > 0
    noResults: root.queryText.length > 0 && root.foundQuery.length > 0 && root.rowCount === 0
    highlighter: root.resultsModel
    playbackPaused: (root.uiBridge.playbackState || "") === "Paused"
    resultMenu: resultMenu
    keyHints: root.hintsFor(root.resultsShown && !!root.selectedRow)
    title: I18n.i18nc("@title:window", "Find in Queue")
    // The scope beside the query says where.
    fieldPlaceholderText: I18n.i18nc("@info:placeholder", "Find by title, artist, album, tag or file name")
    scopeText: I18n.i18nc("@label where the search palette searches", "Queue")
    // The trailing keys end where the rows' lengths do.
    footerRightInset: root.sideInset + resultsView.reservedLane
    fieldAccessibleName: I18n.i18nc("@label accessible name of the search field", "Find in Queue")
    // The filter names are search syntax, the same in every language.
    helpText: I18n.i18nc("@info search help", "Finds tracks in the queue as global search finds them. Use \"quotes\" for phrases. Combine words and filters to narrow results.")
        + '\n\ntitle: · artist: · album: · albumartist: · genre: · year: · date:\n'
        + 'composer: · conductor: · performer: · label: · comment: · lyrics:\n'
        + 'root: · path: · track: · disc:\n\n'
        + I18n.i18nc("@info search help",
            "Up/Down: select · Page Up/Down: move by page\nEnter: play · Shift+Enter: play next · Alt+Enter: show in the queue\nCtrl+F: edit the query · Esc: close")
    // A row as the queue's reads, from the front: while the queue has
    // tracks marked to play next, the row's place among them, in a lane of
    // its own that every row keeps, so marking a second row moves nothing;
    // then its place in the queue, right-aligned in a column as wide as the
    // queue's largest place, in tabular figures, as the queue's own column;
    // then the lead and the title. (The mark sat at the row's far end,
    // beside the length, where the queue has nothing, and a bare number
    // there read as one more figure of the length.)
    // The lane opens and closes with the queue's marks, as the queue's own
    // Next column does, not with the results', so typing never moves the
    // rows. Without it, the places stand in the frame's lead column, under
    // the search glyph, and the covers take the query's axis where the
    // places fit before them, so the titles start one cover after the
    // query (an empty lane, kept for marks that may never come, left the
    // places floating in a gutter and the titles 64 px past the query).
    // With it, the lanes start on the frame's side inset, as everything
    // else in it does, each as wide as its heading or its widest figure,
    // whichever is wider, so "Next" and "#" stand over their own figures;
    // at least 10 px apart, scaled, so a mark and a place never read as
    // one number (from 4 px off the border, 6 px apart, "2" and "21" read
    // as "221", and "Next" ran on over the places); and the places take
    // the query's axis where they fit after the marks. The covers follow
    // the places by the frame's column gap in both, as the titles follow
    // the covers (scaled, it was 29 px at 24 pt against the 12 px after
    // the cover, and the covers missed the query's axis).
    readonly property bool playNextLaneShown: (root.uiBridge.playNextCount || 0) > 0
    readonly property real playNextLaneWidth: Math.max(Math.ceil(markMetrics.advanceWidth),
                                                       Math.ceil(nextHeadingMetrics.advanceWidth))
    readonly property real placeWidth: Math.max(Math.ceil(placeMetrics.advanceWidth),
                                                Math.ceil(placeHeadingMetrics.advanceWidth))
    readonly property real prefixInset: root.sideInset
    readonly property real laneGap: root.uiPalette.scaledSize(10)
    readonly property real placeToLeadGap: root.columnGap
    // Where the marks end, right-aligned in their lane.
    readonly property real playNextRight: root.prefixInset + root.playNextLaneWidth
    readonly property real placeX: root.playNextLaneShown
        ? Math.max(root.frameTextX, root.playNextRight + root.laneGap)
        : Math.max(root.prefixInset, root.frameTextX - root.placeToLeadGap - root.placeWidth)
    leadX: root.placeX + root.placeWidth + root.placeToLeadGap
    // The palette opens where five results fit under their heading.
    leastBodyHeight: root.headingHeight + root.leastResultRows * root.resultHeight
    leastFooterHeight: root.footerHeightFor(root.hintsFor(true))
    bodyHeight: root.resultsShown
        ? root.resultsHeight
        : (noResultsMessage.visible ? noResultsMessage.y + noResultsMessage.height + root.messageGap : 0)

    // The selected result; -1 for none.
    property int selectedIndex: -1
    // What Enter, Shift+Enter, Ctrl+Enter or Alt+Enter pressed while the
    // rows were not yet the results of the query as typed does once they
    // are: "play", "playNext" or "show", as in global search (#723).
    property string pendingAction: ""
    // Counts the rows' changes, for bindings that read rowDataAt().
    property int rowsRevision: 0
    // As in library search, size both columns from the first page, with
    // match emphasis but without playback emphasis. The heading takes
    // space above the list and every result has the same height.
    readonly property var columnNeeds: {
        // advanceWidth() is a function, which a binding cannot follow.
        root.regularMetrics.font
        root.smallMetrics.font
        const page = Math.floor((root.measuredRoom - root.headingHeight) / root.resultHeight)
        const count = Math.min(root.rowCount, page)
        let title = -1
        let context = -1
        for (let i = 0; root.rowsRevision >= 0 && i < count; ++i) {
            const row = root.resultsModel.rowDataAt(i)
            title = Math.max(title, root.titleNeedOf(row.title))
            context = Math.max(context, root.contextNeedOf(root.rowContextParts(row), 0, !root.queryMatches(row.title)))
        }
        return { title: title, context: context }
    }
    titleNeed: root.columnNeeds.title
    contextNeed: root.columnNeeds.context

    // The heading over the results, then as many whole rows as fit, and
    // 6 px under the last where they all fit; the rows are alike in height.
    readonly property real resultsHeight: {
        const room = root.bodyRoom - root.headingHeight
        const all = root.rowCount * root.resultHeight
        if (all + resultsView.bottomMargin <= room) return root.headingHeight + all + resultsView.bottomMargin
        return root.headingHeight + Math.max(0, Math.floor(room / root.resultHeight) * root.resultHeight)
    }

    // Opens the palette with the query field focused, or, while it is open,
    // focuses the field again with its query selected.
    function openPalette() {
        if (root.visible && !root.closing) {
            root.focusQueryField(true)
            return
        }
        root.pendingAction = ""
        root.focusQueueOnClose = false
        root.open()
    }
    onOpened: {
        // The query kept from the last time is searched again, selected,
        // so typing replaces it.
        root.uiBridge.setQueueSearchQuery(root.queryField.text)
        root.focusQueryField(true)
    }
    onAboutToHide: root.pendingAction = ""
    // Closed, the palette searches nothing: the queue's edits start no
    // searches, and the backend lets its copy of the queue go.
    onClosed: {
        root.uiBridge.setQueueSearchQuery("")
        if (root.focusQueueOnClose) {
            root.focusQueueOnClose = false
            root.focusQueue()
        }
    }
    onQueryEdited: {
        root.pendingAction = ""
        if (root.opened) root.uiBridge.setQueueSearchQuery(root.queryField.text)
    }
    onFieldKeyPressed: function(event) { root.handleResultKeys(event) }

    // The keys act on the results of the query as typed (rowsMatchQuery),
    // and wait for them while a search for it runs.
    onRowsMatchQueryChanged: if (root.rowsMatchQuery) root.takePendingAction()
    function deferUntilRowsMatchQuery(action) {
        root.pendingAction = root.rowsMatchQuery ? "" : action
        return root.pendingAction !== ""
    }
    function takePendingAction() {
        const action = root.pendingAction
        root.pendingAction = ""
        if (!root.visible) return
        if (action === "play") root.playSelection()
        else if (action === "playNext") root.togglePlayNextOfSelection()
        else if (action === "show") root.showSelectionInQueue()
    }

    // The queue row of the selected result, or -1.
    function selectedQueueRow() {
        return root.resultsModel && root.selectedIndex >= 0 ? root.resultsModel.queueRowAt(root.selectedIndex) : -1
    }
    function selectIndex(index) {
        if (!root.resultsModel || index < 0 || index >= root.resultsModel.rowCount()) return false
        root.selectedIndex = index
        resultsView.positionViewAtIndex(index, ListView.Contain)
        return true
    }
    function moveSelection(step, wrap) {
        if (root.rowCount === 0) return
        let next = root.selectedIndex < 0 ? (step > 0 ? 0 : root.rowCount - 1) : root.selectedIndex + step
        if (wrap) next = (next + root.rowCount) % root.rowCount
        root.selectIndex(Math.max(0, Math.min(root.rowCount - 1, next)))
    }
    readonly property int pageRows: Math.max(1, Math.floor(resultsView.height / root.resultHeight) - 1)

    // Enter: play the row, without replacing the queue, and close.
    function playSelection() {
        if (root.deferUntilRowsMatchQuery("play")) return
        const row = root.selectedQueueRow()
        if (row < 0) return
        root.uiBridge.jumpToQueueRow(row)
        root.close()
    }
    // Shift+Enter or Ctrl+Enter: mark the row to play next, or unmark it;
    // the palette stays open for more, as global search's Add to Queue.
    function togglePlayNextOfSelection() {
        if (root.deferUntilRowsMatchQuery("playNext")) return
        const row = root.selectedQueueRow()
        if (row >= 0) root.uiBridge.togglePlayNext([row])
    }
    // Alt+Enter: select the row in the queue and show it there.
    // Properties of the selected result's track.
    function showSelectionProperties() {
        const row = root.selectedQueueRow()
        const path = row >= 0 ? root.uiBridge.queuePathAt(row) : ""
        if (path && path.length > 0) {
            root.openProperties({ subject: "track", title: "", items: [{ kind: "track", path: path }] })
        }
    }

    function showSelectionInQueue() {
        if (root.deferUntilRowsMatchQuery("show")) return
        const row = root.selectedQueueRow()
        if (row < 0) return
        root.focusQueueOnClose = true
        root.close()
        root.showQueueRow(row)
    }

    // The keys of the field and the results.
    function handleResultKeys(event) {
        const enterKey = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
        if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_F) {
            root.focusQueryField(true)
        } else if (enterKey) {
            if (event.modifiers & Qt.AltModifier) root.showSelectionInQueue()
            else if (event.modifiers & Qt.ControlModifier) root.togglePlayNextOfSelection()
            // Play Next takes Shift alone, as in global search; Shift with
            // Meta does nothing, rather than play the row.
            else if (event.modifiers & Qt.ShiftModifier) {
                if ((event.modifiers & ~Qt.KeypadModifier) === Qt.ShiftModifier) root.togglePlayNextOfSelection()
            } else root.playSelection()
        } else if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
            root.pendingAction = ""
            root.moveSelection(event.key === Qt.Key_Down ? 1 : -1, true)
        } else if (event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp) {
            root.pendingAction = ""
            root.moveSelection(event.key === Qt.Key_PageDown ? root.pageRows : -root.pageRows, false)
        } else return false
        event.accepted = true
        return true
    }

    Connections {
        target: root.resultsModel
        ignoreUnknownSignals: true
        // New results: the best match for a new query, which the rows keep
        // in queue order, scrolled into view (#1040); for the same query,
        // searched again after the queue changed, the row selected before
        // where it still is.
        function onModelAboutToBeReset() {
            root.keptQueueRow = root.resultsQuery === root.queryField.text ? root.selectedQueueRow() : -1
        }
        function onModelReset() {
            root.resultsQuery = root.queryField.text
            root.rowsRevision += 1
            resultsView.cancelFlick()
            const kept = root.keptQueueRow >= 0 && root.resultsModel ? root.resultsModel.indexOfQueueRow(root.keptQueueRow) : -1
            root.keptQueueRow = -1
            if (kept >= 0) {
                root.selectIndex(kept)
            } else {
                // The model's own count: the palette's follows its signal,
                // which comes after the reset.
                const count = root.resultsModel ? root.resultsModel.rowCount() : 0
                const best = count > 0 ? Math.max(0, root.resultsModel.bestIndex()) : -1
                root.selectedIndex = best
                resultsView.positionViewAtBeginning()
                if (best > 0) resultsView.positionViewAtIndex(best, ListView.Contain)
            }
        }
        // A row the queue lost leaves the results; the selection stays on
        // its row, or moves to the row after it.
        function onRowsRemoved(parent, first, last) {
            root.rowsRevision += 1
            if (root.selectedIndex > last) {
                root.selectedIndex -= last - first + 1
            } else if (root.selectedIndex >= first) {
                // The menu of the result removed acts on no other row.
                resultMenu.dismiss()
                root.selectedIndex = Math.min(first, root.resultsModel.rowCount() - 1)
            }
        }
        // A run of results moved with their rows: the selection stays on
        // its result.
        function onRowsMoved(parent, start, end, destination, row) {
            root.rowsRevision += 1
            const index = root.selectedIndex
            if (index < 0) return
            const count = end - start + 1
            const to = row > start ? row - count : row
            if (index >= start && index <= end) {
                root.selectedIndex = to + (index - start)
            } else {
                const rest = index > end ? index - count : index
                root.selectedIndex = rest >= to ? rest + count : rest
            }
        }
        function onDataChanged() {
            root.rowsRevision += 1
        }
    }
    property int keptQueueRow: -1

    // The queue's place of a row, as the queue's column writes it.
    function placeText(queueRow) {
        return Number(queueRow + 1).toLocaleString(Qt.locale(), "f", 0)
    }
    // A result's details after its title, in parts: who and where it is
    // from, and its genre where the query matched it.
    function rowContextParts(row) {
        const parts = [[row.artist || "", row.album || ""].filter(function(value) { return value.length > 0 }).join(" — ")]
        if (row.genre && root.queryMatches(row.genre)) parts.push(row.genre)
        return parts.filter(function(value) { return value.length > 0 })
    }
    function rowContext(row) {
        return root.rowContextParts(row).join(root.contextSeparator)
    }
    // Its context in runs, the matches semibold, where its title has no
    // match, as global search's (SearchPalette.contextMatchRuns); [] for
    // any other row.
    function contextRuns(row, room, isNow) {
        if (isNow || root.queryMatches(row.title)) return []
        return root.contextMatchRuns(root.rowContextParts(row), 0, room)
    }
    // As wide as the last place among the marked tracks, at least one
    // figure, in the marks' font: a mark from the 10th on keeps the size of
    // the first nine (shrunk to a lane of one figure, it was drawn
    // smaller).
    TextMetrics {
        id: markMetrics
        text: String(Math.max(1, root.uiBridge.playNextCount || 0))
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.weight: Font.DemiBold
        font.features: root.uiPalette.tabularFigures
    }
    // As wide as the queue's last place, at least two figures.
    TextMetrics {
        id: placeMetrics
        text: root.placeText(Math.max(9, (root.uiBridge.queueLength || 0) - 1))
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.features: root.uiPalette.tabularFigures
    }
    // The lanes' headings, in the font they are drawn in.
    TextMetrics {
        id: nextHeadingMetrics
        text: root.nextHeadingText
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
    }
    TextMetrics {
        id: placeHeadingMetrics
        text: root.placeHeadingText
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
    }
    readonly property string nextHeadingText: I18n.i18nc(
        "@title:column the places of the queue's tracks marked to play next", "Next")
    readonly property string placeHeadingText: I18n.i18nc(
        "@title:column short heading over the queue places of Find in Queue's results", "#")

    // The selected row's data, for the key hints and the menu.
    readonly property var selectedRow: root.rowsRevision >= 0 && root.selectedIndex >= 0 && root.resultsModel
        && root.selectedIndex < root.rowCount ? root.resultsModel.rowDataAt(root.selectedIndex) : null
    // Whether Shift+Enter unmarks the selected row rather than marking it.
    readonly property bool selectedPlaysNext: !!root.selectedRow && (root.selectedRow.playNext || 0) > 0
    readonly property string playNextAction: I18n.i18nc("@info:shortcut action", "Play Next")
    // Unmarking in the feature's own name, as the queue's menu has it.
    readonly property string removeFromPlayNextAction: I18n.i18nc("@info:shortcut action", "Remove from Play Next")
    function hintsFor(withResult) {
        if (!withResult) return root.keyHintsWith([])
        return root.keyHintsWith([
            { key: I18n.i18nc("@info:shortcut key name", "Enter"), action: I18n.i18nc("@info:shortcut action", "Play") },
            // The last of the row's actions: on one line it has its own
            // width, and only its group's end moves as the selection moves
            // between marked and unmarked rows. Its widest keeps where the
            // pairs wrap from changing with it.
            { key: I18n.i18nc("@info:shortcut key name", "Shift+Enter"),
              action: root.selectedPlaysNext ? root.removeFromPlayNextAction : root.playNextAction,
              actions: [root.playNextAction, root.removeFromPlayNextAction] },
            { key: I18n.i18nc("@info:shortcut key name", "Alt+Enter"), action: I18n.i18nc("@info:shortcut action", "Show in Queue"),
              trailing: true }
        ])
    }

    // The results' heading, global search's: "Tracks" over the titles, "#"
    // over the places, and while the queue has marks, "Next" over their
    // lane, so the numbers before a title say what they count from the
    // first result on (without a mark, the sparse places, as 1, 21 and 37,
    // went unexplained, and the labels appeared only with a mark). "#" and
    // "Next" are column labels, as the queue's header has them, regular and
    // right-aligned over their figures; "Tracks", the group's heading,
    // semibold. It stays as the rows scroll, and its line over the first
    // row matches the 6 px under the last.
    Item {
        id: resultsHeading
        objectName: "queueSearchResultsHeading"
        visible: root.resultsShown
        width: parent.width
        height: root.headingHeight
        HeadingColumnLabel {
            objectName: "queueSearchResultsHeadingNext"
            x: root.playNextRight - width
            width: root.playNextLaneWidth
            visible: root.playNextLaneShown
            text: root.nextHeadingText
        }
        HeadingColumnLabel {
            objectName: "queueSearchResultsHeadingPlace"
            x: root.placeX
            width: root.placeWidth
            text: root.placeHeadingText
        }
        Text {
            objectName: "queueSearchResultsHeadingTitle"
            x: root.titleX
            width: parent.width - x - root.sideInset
            height: parent.height
            bottomPadding: root.headingBottomPadding
            verticalAlignment: Text.AlignBottom
            textFormat: Text.PlainText
            text: I18n.i18nc("@title:group search results", "Tracks")
            elide: Text.ElideRight
            font.family: root.uiPalette.baseFont.family
            font.pointSize: root.uiPalette.smallPointSize
            font.weight: Font.DemiBold
            color: root.uiPalette.textSecondary
        }
    }

    Components.SearchPaletteResultsView {
        id: resultsView
        searchPalette: root
        y: resultsHeading.height
        height: parent.height - y
        model: root.resultsModel || []
        currentIndex: root.selectedIndex
        // The selected result stays in view as the list's room changes:
        // new results select their best match before the palette has
        // grown to show it (#1040).
        onHeightChanged: if (root.selectedIndex >= 0) positionViewAtIndex(root.selectedIndex, ListView.Contain)
        Keys.onPressed: function(event) {
            if (root.handleResultKeys(event)) return
            if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                root.selectIndex(event.key === Qt.Key_Home ? 0 : root.rowCount - 1)
                event.accepted = true
            }
        }
        delegate: Item {
            id: resultRow
            objectName: "queueSearchResultRow"
            required property int index
            required property var model
            // Read as properties of their own: a pooled row keeps
            // them, where `model` reads undefined (#772).
            required property string coverUrl
            required property int queueRow
            required property int playNext
            readonly property bool selected: index === root.selectedIndex
            readonly property bool hovered: rowMouse.containsMouse
            // The row that plays or is paused now: its own row, not
            // another row of its file.
            readonly property bool isNow: queueRow === root.uiBridge.playingQueueIndex
                && (root.uiBridge.playbackState || "Stopped") !== "Stopped"
            readonly property var titleRuns: root.titleRuns(model.title, isNow)
            readonly property color titleColor: !isNow ? root.uiPalette.text
                : (selected ? root.uiPalette.nowSelected : root.uiPalette.now)
            readonly property color secondaryColor: selected
                ? root.uiPalette.textSecondarySelected : root.uiPalette.textSecondary
            readonly property string context: root.rowContext(model)
            // The context's room: up to the length's column.
            readonly property real contextWidth: Math.max(0, lengthText.x - root.columnGap - root.contextX)
            readonly property var contextRuns: root.contextRuns(model, contextWidth, isNow)
            readonly property string playNextText: playNext > 0
                ? I18n.i18nc("@info accessible state of a queue row marked to play next, %1 is its place in their order",
                             "plays next, number %1", playNext)
                : ""
            readonly property string playbackStateText: !isNow ? ""
                : ((root.uiBridge.playbackState || "") === "Paused"
                    ? I18n.i18nc("@info accessible state of the current queue row", "paused")
                    : I18n.i18nc("@info accessible state of the current queue row", "playing"))
            width: ListView.view.width
            height: root.resultHeight
            Accessible.role: Accessible.ListItem
            Accessible.name: [
                I18n.i18nc("@info accessible place of a queue row", "Number %1", root.placeText(queueRow)),
                model.title || "",
                resultRow.context,
                model.lengthText || "",
                playbackStateText,
                playNextText
            ].filter(function(part) { return part.length > 0 }).join(", ")
            Accessible.selectable: true
            Accessible.selected: selected

            Components.RowBackground {
                id: resultRowBackground
                uiPalette: root.uiPalette
                hovered: resultRow.hovered
                selected: resultRow.selected
                active: root.resultSelectionActive
                focused: false
                scrollbarLane: resultsView.scrollbarLane
            }
            // The row's place among the rows marked to play next, in
            // its lane, as the queue's row shows it.
            Components.PlayNextMark {
                objectName: "queueSearchResultPlayNext"
                uiPalette: root.uiPalette
                place: resultRow.playNext
                count: root.uiBridge.playNextCount || 0
                selected: resultRow.selected
                // Under the pointer, and on the hover tint as long as it
                // shows, which a selected row's tint covers here.
                hovered: (resultRow.hovered || resultRowBackground.hoverShown) && !resultRow.selected
                x: root.playNextRight - width
                width: root.playNextLaneWidth
                y: resultPlace.y + resultPlace.baselineOffset - baselineOffset
                height: implicitHeight
                // The row's pointer area takes the hover: its pointer
                // over the lane.
                pointerOver: rowMouse.containsMouse && rowMouse.mouseX >= x && rowMouse.mouseX < x + width
            }
            // The row's place in the queue, in the queue's tertiary
            // ink and tabular figures.
            Text {
                id: resultPlace
                objectName: "queueSearchResultPlace"
                x: root.placeX
                width: root.placeWidth
                height: parent.height
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignRight
                textFormat: Text.PlainText
                text: root.placeText(resultRow.queueRow)
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.smallPointSize
                font.features: root.uiPalette.tabularFigures
                color: root.uiPalette.textTertiaryOn(resultRow.selected, resultRow.hovered)
            }
            Components.SearchPaletteCoverLead {
                searchPalette: root
                coverUrl: resultRow.coverUrl
                isNow: resultRow.isNow
            }
            Components.SearchPaletteTitleRun {
                searchPalette: root
                run: resultRow.titleRuns.length > 0 ? resultRow.titleRuns[0] : null
                color: resultRow.titleColor
            }
            Components.SearchPaletteTitleRun {
                searchPalette: root
                run: resultRow.titleRuns.length > 1 ? resultRow.titleRuns[1] : null
                color: resultRow.titleColor
            }
            Components.SearchPaletteTitleRun {
                searchPalette: root
                run: resultRow.titleRuns.length > 2 ? resultRow.titleRuns[2] : null
                color: resultRow.titleColor
            }
            Components.SearchPaletteTitleRun {
                searchPalette: root
                run: resultRow.titleRuns.length > 3 ? resultRow.titleRuns[3] : null
                color: resultRow.titleColor
            }
            Components.SearchPaletteTitleRun {
                searchPalette: root
                run: resultRow.titleRuns.length > 4 ? resultRow.titleRuns[4] : null
                color: resultRow.titleColor
            }
            // The context, whole and regular; where the title has
            // no match, in runs, its matches semibold
            // (root.contextRuns). The first run, or the whole.
            Components.SearchPaletteContextRun {
                searchPalette: root
                first: true
                run: resultRow.contextRuns.length > 0 ? resultRow.contextRuns[0] : null
                wholeText: resultRow.context
                wholeWidth: resultRow.contextWidth
                restColor: resultRow.secondaryColor
            }
            Components.SearchPaletteContextRun {
                searchPalette: root
                run: resultRow.contextRuns.length > 1 ? resultRow.contextRuns[1] : null
                restColor: resultRow.secondaryColor
            }
            Components.SearchPaletteContextRun {
                searchPalette: root
                run: resultRow.contextRuns.length > 2 ? resultRow.contextRuns[2] : null
                restColor: resultRow.secondaryColor
            }
            Components.SearchPaletteContextRun {
                searchPalette: root
                run: resultRow.contextRuns.length > 3 ? resultRow.contextRuns[3] : null
                restColor: resultRow.secondaryColor
            }
            Components.SearchPaletteContextRun {
                searchPalette: root
                run: resultRow.contextRuns.length > 4 ? resultRow.contextRuns[4] : null
                restColor: resultRow.secondaryColor
            }
            Text {
                id: lengthText
                objectName: "queueSearchResultLength"
                x: parent.width - root.sideInset - resultsView.reservedLane - width
                width: Math.max(root.lengthWidth, Math.ceil(implicitWidth))
                height: parent.height
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignRight
                textFormat: Text.PlainText
                text: resultRow.model.lengthText || ""
                font.family: root.uiPalette.baseFont.family
                font.pointSize: root.uiPalette.smallPointSize
                font.features: root.uiPalette.tabularFigures
                color: resultRow.secondaryColor
            }

            MouseArea {
                id: rowMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onPressed: function(mouse) {
                    mouse.accepted = !root.searching
                }
                onClicked: function(mouse) {
                    if (root.searching) return
                    root.selectedIndex = resultRow.index
                    if (mouse.button === Qt.RightButton) {
                        resultMenu.popupAt(rowMouse, mouse.x, mouse.y)
                    } else {
                        resultsView.forceActiveFocus()
                    }
                }
                onDoubleClicked: function(mouse) {
                    if (mouse.button === Qt.LeftButton && !root.searching) root.playSelection()
                }
            }
        }
    }

    Components.SearchPaletteNoResults {
        id: noResultsMessage
        searchPalette: root
        titleText: I18n.i18nc("@info", "No matches for “%1” in the queue", root.foundQuery)
    }

    // The Menu key and Shift+F10 open the selected result's menu under
    // its row.
    Shortcut {
        sequences: ["Menu", "Shift+F10"]
        context: Qt.WindowShortcut
        enabled: root.opened && root.resultsShown && !root.searching && !resultMenu.visible
            && !!root.selectedRow
        onActivated: {
            resultsView.positionViewAtIndex(root.selectedIndex, ListView.Contain)
            const row = resultsView.itemAtIndex(root.selectedIndex)
            if (row) resultMenu.popupAt(row, 0, row.height)
            else resultMenu.popupAt(resultsView, 0, 0)
        }
    }
    Components.AppMenu {
        id: resultMenu
        objectName: "queueSearchResultMenu"

        Components.KeyHintMenuItem {
            objectName: "queueSearchPlayItem"
            text: I18n.i18nc("@action:inmenu", "Play")
            icon.name: "media-playback-start"
            keyHint: I18n.i18nc("@info:shortcut key name", "Enter")
            onTriggered: root.playSelection()
        }
        Components.KeyHintMenuItem {
            objectName: "queueSearchPlayNextItem"
            text: root.selectedPlaysNext ? I18n.i18nc("@action:inmenu", "Remove from Play Next")
                                         : I18n.i18nc("@action:inmenu", "Play Next")
            // As the queue's: Breeze's "add next" to a list for marking,
            // its line glyph for "none" for unmarking.
            icon.name: root.selectedPlaysNext ? "dialog-cancel" : "media-playlist-append-next"
            keyHint: I18n.i18nc("@info:shortcut key name", "Shift+Enter")
            onTriggered: root.togglePlayNextOfSelection()
        }
        MenuSeparator {}
        Components.KeyHintMenuItem {
            objectName: "queueSearchShowItem"
            text: I18n.i18nc("@action:inmenu", "Show in Queue")
            icon.name: "view-media-playlist"
            keyHint: I18n.i18nc("@info:shortcut key name", "Alt+Enter")
            onTriggered: root.showSelectionInQueue()
        }
        MenuSeparator {}
        Components.AppMenuItem {
            objectName: "queueSearchPropertiesItem"
            text: I18n.i18nc("@action:inmenu", "Properties")
            icon.name: "document-properties"
            onTriggered: root.showSelectionProperties()
        }
    }

    // A label of the heading over a column of figures, as the queue's
    // header's: regular, secondary, right-aligned over its figures.
    component HeadingColumnLabel: Text {
        height: parent ? parent.height : 0
        bottomPadding: root.headingBottomPadding
        verticalAlignment: Text.AlignBottom
        horizontalAlignment: Text.AlignRight
        textFormat: Text.PlainText
        elide: Text.ElideRight
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        color: root.uiPalette.textSecondary
        Accessible.ignored: true
    }
}
