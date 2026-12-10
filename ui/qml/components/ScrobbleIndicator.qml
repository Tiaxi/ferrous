// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "." as Components
import "../logic/FormatUtils.js" as FormatUtils
import "../logic/KeyUtils.js" as KeyUtils

// The status bar's Last.fm slot (#373, #470): the Last.fm glyph, with a
// short bar beside it, and a few words before it when something needs
// saying (a 10 px glyph inside a ring was a smudge at 1x, and its states
// looked alike).
// The glyph's ink is centred on the slot, on whole pixels, clear of the
// slot's focus ring by 2 px at any font. Its glyphs are one family (a grid
// of squares for the "as", a staircase for its strike and thin
// antialiased strokes for offline read as three hands): outlines drawn for
// 16 px with their straight edges on whole pixels and their corners as
// arcs, all 16 px.
// The bar is beside the glyph, 6 px before it and centred on its ink: a
// trough 28 by 6 px at the default font, with round ends, longer and
// thicker with a larger one, and as thick as the scan bar at any font (16
// px long under the glyph, it read as an underline, part of the glyph, and
// its share was hard to make out at 1x; 5 px thick, 1 px under the scan
// bar, its share was slower to pick out than the scan's).
// The trough is the scan's: a 1 px frame at 3:1 on the status bar with the
// view inside it, and inset in the frame the listening done towards the
// scrobble, 4 px thick, in the status bar's progress fill, the glyph's own
// ink, so that the whole and the share done both read at 1x, and the bar
// is never louder than its glyph (in a fill brighter than the glyph's
// letters, being sent was the slot's loudest mark; on a solid trough
// midway between the status bar and the fill, neither edge reached 3:1).
// It is under half the scan bar's length, and the scan bar has its words
// and its percent beside it (the scan bar is 72 by 6 px), so that it does
// not read as a second scan or a download. Its ends are round as the scan
// bar's, the status bar's one shape of a bar (with square ends beside the
// scan's round ones, the two looked to come from two toolkits).
// - Listening: the glyph in the secondary colour, and the bar filling its
//   trough with the listening done towards the scrobble, from a short mark
//   at the left; the tooltip says how much is left. Both come from the scrobbler's listened
//   time, which a seek doesn't move and a pause holds; a new play (a new
//   track, a replay, Repeat One) starts it over. Listening always has the
//   trough and the mark and scrobbled has neither, so the two differ
//   before any listening too.
// - Not scrobbled: once playback has stopped, by the end of the queue or
//   a stop, after a play that ended before its scrobble point. The glyph
//   in the tertiary colour, and before it, 4 px off it, a small
//   solid square in the same ink, the shape Ferrous stops with, and no
//   trough; the tooltip says it was not scrobbled and how far the play
//   got. So it differs from scrobbled, the glyph alone, by shape (by its
//   tint alone, the two looked alike at 1x), and from listening by shape
//   too: there is no trough, so it never reads as progress going on or
//   stopped part way (held as a quieter fill, it read as listening at a
//   glance; as an upright mark across the empty trough at the share
//   reached, it read as another position of the bar, or as a fader's
//   thumb). A short play is routine, so it has no words: words in the slot
//   always mean scrobbles waiting or a failure ("Not scrobbled" read as a
//   problem with Last.fm). A seek never decides it: the countdown goes on
//   while the track plays.
// - Being sent: the bar full, from the moment the play reaches its
//   scrobble point, while the send goes on in the background. Only then:
//   listening stops short of full.
// - Scrobbled: once Last.fm has accepted it, the glyph alone in the
//   secondary colour, so that the routine success is no louder than the
//   status bar's other words.
// - Queued: "3 scrobbles waiting (offline)" and the glyph in the
//   secondary colour, only while scrobbles stay queued: after a send
//   failed, or while Last.fm holds them back. The words say why (a generic
//   offline glyph in the glyph's place lost what was waiting).
// - Failed: "Scrobble failed" in the text colour and the glyph in the
//   negative colour, without the bar: the status bar's one treatment of an
//   error, as its new issues.
// - Paused by the user: the glyph struck through (#470), its letters in
//   the tertiary colour and the strike over them in the text colour, in a
//   clear casing, without the bar (in one colour the strike's clear space
//   took so much of the letters that neither read at 1x).
// Without words, the slot keeps the bar's room before the glyph in every
// state, empty where there is no bar, so that its width stays as it is
// when a play is scrobbled, ends short or is paused, and nothing beside it
// moves. Its hover and press fill, its focus ring, its tooltip and where
// the pointer reaches it hug what it draws, not that room: the glyph, the
// stop square and the glyph, or the bar and the glyph (a 58 px box around
// a 16 px glyph read as a button with its label missing).
// - Otherwise (not eligible, skipped, signed out): nothing; nor while the
//   playback engine has stopped or is not running, as the status bar's
//   other track sections: the scrobbler runs in it, so what the slot
//   showed was stale and a click or its menu could not reach it.
// Clicking it pauses or resumes scrobbling; its menu has the settings.
AbstractButton {
    id: root

    required property var uiBridge
    required property var uiPalette

    // The Last.fm preferences were asked for.
    signal settingsRequested()

    // Whether the playback engine, where the scrobbler runs, is running:
    // the status bar sets it.
    property bool engineRunning: true

    readonly property bool shown: root.engineRunning
        && root.uiBridge.lastFmShowScrobbleProgress
        && root.uiBridge.lastFmScrobblingEnabled
        && root.uiBridge.lastFmAuthState === 2
    readonly property bool paused: root.uiBridge.lastFmScrobblingPaused
    readonly property int scrobbleState: root.uiBridge.lastFmScrobbleState
    readonly property int ineligibility: root.uiBridge.lastFmScrobbleIneligibility
    readonly property int listenedMs: root.uiBridge.lastFmScrobbleListenedMs
    readonly property int thresholdMs: root.uiBridge.lastFmScrobbleThresholdMs
    readonly property int pendingCount: Math.max(0, Number(root.uiBridge.lastFmPendingScrobbleCount) || 0)

    // What the slot shows: "hidden", "listening", "notScrobbled",
    // "scrobbled", "queued", "failed", "paused" or "empty". The scrobble
    // states and reasons are BinaryBridgeCodec::ScrobbleState and
    // ScrobbleIneligibility.
    readonly property string look: {
        if (!root.shown) {
            return "hidden"
        }
        if (root.paused) {
            return "paused"
        }
        if (root.scrobbleState === 4) {
            return "failed"
        }
        // Scrobbles wait while Last.fm can't be reached, or holds them
        // back. A scrobble on its way for the first time doesn't wait: the
        // bar fills at once, and the slot says it waits only if the send
        // fails.
        if (root.pendingCount > 0) {
            return "queued"
        }
        if (root.scrobbleState === 1) {
            return "listening"
        }
        // A scrobble held until the track ends looks as one being sent:
        // the listening is done either way. Its tooltip tells them apart.
        if (root.scrobbleState === 2 || root.scrobbleState === 3 || root.scrobbleState === 8) {
            return "scrobbled"
        }
        if (root.scrobbleState === 6 && root.ineligibility === 3) {
            return "notScrobbled"
        }
        return "empty"
    }
    readonly property bool occupied: root.look !== "hidden" && root.look !== "empty"

    // The listening done and still needed, in whole seconds: the slot
    // changes at most once a second while the track plays, and not at all
    // while it is paused. The scrobble point is whole seconds.
    readonly property int listenedSeconds: Math.floor(Math.max(0, root.listenedMs) / 1000)
    readonly property int thresholdSeconds: Math.ceil(Math.max(0, root.thresholdMs) / 1000)
    readonly property int secondsLeft: Math.max(0, root.thresholdSeconds - root.listenedSeconds)

    // The glyph: 16 px, drawn for 1x on whole pixels, and larger with a
    // larger font, as the status bar's other glyphs are.
    readonly property int glyphSize: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.small)
    // The glyph's ink, in its 16 px drawing: columns 1 to 14 and rows 3 to
    // 12, centred in it.
    readonly property int inkTop: Math.round(root.glyphSize * 3 / 16)
    readonly property int inkBottom: Math.round(root.glyphSize * 13 / 16)
    // The bar's trough beside it: 28 by 6 px at the default font, longer
    // and thicker with a larger one, 6 px before the glyph's box. Its frame
    // is 1 px, 2 px from 32 px glyphs; the bar fills what is inside it,
    // 26 by 4 px. As thick as the status bar's scan bar, a fifth of the
    // glyph and at least 4 px inside the frame, 12 px in all at 24 pt.
    readonly property int troughWidth: root.uiPalette.scaledSize(28)
    readonly property int troughFrame: Math.max(1, Math.floor(root.glyphSize / 16))
    readonly property int barWidth: root.troughWidth - 2 * root.troughFrame
    readonly property int barHeight: Math.max(4, Math.round(root.glyphSize / 5))
    readonly property int troughHeight: root.barHeight + 2 * root.troughFrame
    readonly property int barGap: root.uiPalette.scaledSize(6)
    // The trough's top, from the glyph's: centred on its ink, on a whole
    // pixel.
    readonly property int barY: Math.round((root.inkTop + root.inkBottom - root.troughHeight) / 2)
    // What is centred on the slot: the ink.
    readonly property int unitHeight: root.inkBottom - root.inkTop
    // The focus ring's width, and the clear space inside it around the ink
    // and the bar.
    readonly property int focusRingWidth: 2
    readonly property int focusRingClearance: 2
    // The least height of the slot: the ink, clear of the focus ring. The
    // status bar is at least this and 1 px either side tall.
    readonly property int minimumBlockHeight: root.inkBottom - root.inkTop
        + 2 * (root.focusRingWidth + root.focusRingClearance)
    // The slot's height when nothing in it needs more: the status bar sets
    // it to its controls' height, so the slot is centred in the bar on whole
    // pixels and the glyph on the slot.
    property int blockHeight: 22
    // From the slot's top up to the status bar's, which the keyboard's menu
    // stays above: the status bar sets it.
    property real roomToBarTop: 0
    // The empty part of the bar's room, from the slot's left, where there
    // are no words: all of it beside the glyph alone, and before the stop
    // square, the room it leaves. The slot's box starts after it.
    readonly property int emptyRoom: {
        if (root.labelText.length > 0 || root.barShown) {
            return 0
        }
        return root.stopMarkShown
            ? root.troughWidth + root.barGap - root.stopMarkGap - root.stopMarkSize
            : root.troughWidth + root.barGap
    }
    // Last.fm accepted the scrobble.
    readonly property bool scrobbleAccepted: root.look === "scrobbled" && root.scrobbleState === 3
    // The trough and the bar in it: while listening, and while the
    // scrobble is being sent.
    readonly property bool barShown: root.look === "listening"
        || (root.look === "scrobbled" && !root.scrobbleAccepted)
    // How much of the trough the bar fills, 0 to 1: the listening done, by
    // whole device pixels of the trough, so a long scrobble point redraws
    // it more rarely still; full once the play has reached it.
    readonly property real barProgress: {
        if (root.look === "scrobbled") {
            return root.barShown ? 1 : 0
        }
        if (root.look !== "listening" || root.thresholdSeconds <= 0) {
            return 0
        }
        const steps = Math.max(1, Math.round(root.barWidth * Math.max(1, Screen.devicePixelRatio)))
        return Math.floor(Math.min(1, root.listenedSeconds / root.thresholdSeconds) * steps) / steps
    }
    // The bar and its framed trough: the status bar's progress colours,
    // the scan bar's: the fill is the glyph's ink (the trough at 20% text
    // was 1.9:1 / 1.5:1 on the status bar).
    readonly property color barColor: root.uiPalette.statusBarFill
    readonly property color troughColor: root.uiPalette.statusBarTrough
    readonly property color troughFrameColor: root.uiPalette.statusBarTroughFrame
    // After a play that ended short: a solid square in the glyph's tertiary
    // ink, before the glyph, centred on its ink. 6 px at the default font, larger with a larger one, on the ink's
    // whole pixels: under half the ink's height, a mark beside the glyph
    // rather than a second glyph.
    readonly property bool stopMarkShown: root.look === "notScrobbled"
    // The square's gap before the glyph: 4 px at the default font, nearer
    // than the bar's, so the square reads as the glyph's own mark (a bar's
    // 6 px left it looking apart from the glyph at 1x).
    readonly property int stopMarkGap: root.uiPalette.scaledSize(4)
    readonly property int stopMarkSize: {
        const size = Math.round(root.glyphSize * 6 / 16)
        return (root.unitHeight - size) % 2 === 0 ? size : size + 1
    }
    // While listening, the bar is never less than a short mark from the
    // left, so that listening that has just started reads apart from a
    // scrobble, which has no bar (at 0% it was the trough alone); and it
    // stops as short a mark before the trough's end, so that only a decided
    // scrobble fills it (the last of the listening looked like sending).
    readonly property int minimumBarLength: Math.max(3, Math.round(root.glyphSize * 3 / 16))
    readonly property real barLength: {
        if (root.look === "listening") {
            return Math.max(root.minimumBarLength,
                Math.min(root.barWidth - root.minimumBarLength, root.barWidth * root.barProgress))
        }
        return root.look === "scrobbled" ? root.barWidth * root.barProgress : 0
    }

    // The slot's words, before the glyph.
    readonly property string labelText: {
        switch (root.look) {
        case "queued":
            return I18n.i18ncp("@info:status Last.fm can't be reached",
                "%1 scrobble waiting (offline)", "%1 scrobbles waiting (offline)",
                root.pendingCount)
        case "failed":
            return I18n.i18nc("@info:status", "Scrobble failed")
        default:
            return ""
        }
    }

    // What the slot says: its tooltip and accessible name.
    readonly property string stateText: {
        switch (root.look) {
        case "listening":
            return root.thresholdSeconds > 0
                ? I18n.i18nc("@info:tooltip %1 is a duration", "Last.fm: %1 to scrobble",
                    FormatUtils.formatClockTime(root.secondsLeft))
                : I18n.i18nc("@info:tooltip", "Last.fm: listening")
        case "notScrobbled":
            return I18n.i18nc("@info %1 and %2 are durations",
                "Last.fm: not scrobbled. Played %1 of the %2 needed.",
                FormatUtils.formatClockTime(root.listenedSeconds),
                FormatUtils.formatClockTime(root.thresholdSeconds))
        case "scrobbled":
            if (root.scrobbleState === 3) {
                return I18n.i18nc("@info:tooltip", "Last.fm: scrobbled")
            }
            return root.scrobbleState === 8
                ? I18n.i18nc("@info:tooltip the scrobble is sent once the track ends or another starts",
                    "Last.fm: scrobble queued until the track ends or changes")
                : I18n.i18nc("@info:tooltip", "Last.fm: sending the scrobble")
        case "queued":
            return root.uiBridge.lastFmScrobbleMessage.length > 0
                ? I18n.i18ncp("@info:tooltip %2 is the reason",
                    "Last.fm can't be reached (%2). %1 scrobble is waiting to be sent.",
                    "Last.fm can't be reached (%2). %1 scrobbles are waiting to be sent.",
                    root.pendingCount, root.uiBridge.lastFmScrobbleMessage)
                : I18n.i18ncp("@info:tooltip",
                    "Last.fm can't be reached. %1 scrobble is waiting to be sent.",
                    "Last.fm can't be reached. %1 scrobbles are waiting to be sent.",
                    root.pendingCount)
        case "failed":
            return root.uiBridge.lastFmScrobbleMessage.length > 0
                ? I18n.i18nc("@info:tooltip %1 is the reason", "Last.fm didn't accept the scrobble: %1",
                    root.uiBridge.lastFmScrobbleMessage)
                : I18n.i18nc("@info:tooltip", "Last.fm didn't accept the scrobble.")
        case "paused":
            return I18n.i18nc("@info:tooltip", "Last.fm: scrobbling is paused")
        default:
            return ""
        }
    }

    // After a failure, what to do about it, and where: Configure's Last.fm
    // page says what went wrong in words and reconnects the account
    // (Last.fm's reason alone, such as "Invalid session key", left the user
    // with a protocol term and nowhere to go), and the slot's own menu opens
    // it (the item's name alone left the user to find where it was).
    readonly property string recoveryText: root.look === "failed"
        ? I18n.i18nc("@info:tooltip after a failed scrobble; Last.fm Settings is the name of an item in the "
            + "indicator's context menu", "Right-click for Last.fm Settings to check your account.")
        : ""
    // Last.fm's reason, labelled as its reply, so it reads apart from the
    // summary over it and the advice under it.
    readonly property string replyText: root.uiBridge.lastFmScrobbleMessage.length > 0
        ? I18n.i18nc("@info:tooltip %1 is Last.fm's reason, such as \"Invalid session key\"",
            "Last.fm replied: %1", root.uiBridge.lastFmScrobbleMessage)
        : ""

    // The tooltip: what the slot says, and after a play that ended short,
    // on two lines, the state and how far the play got (on one, it wrapped
    // to three lines and left "needed." alone on the last). After a
    // failure, the failure, Last.fm's reply on a line of its own, and what
    // to do.
    readonly property string toolTipText: {
        switch (root.look) {
        case "notScrobbled":
            return I18n.i18nc("@info:tooltip %1 and %2 are durations; keep the line break",
                "Last.fm: not scrobbled\nPlayed %1 of the %2 needed.",
                FormatUtils.formatClockTime(root.listenedSeconds),
                FormatUtils.formatClockTime(root.thresholdSeconds))
        case "failed":
            return [I18n.i18nc("@info:tooltip", "Last.fm didn't accept the scrobble."),
                root.replyText, root.recoveryText]
                .filter(line => line.length > 0).join("\n")
        default:
            return root.stateText
        }
    }

    readonly property string glyphSource: {
        switch (root.look) {
        case "paused":
            return Qt.resolvedUrl("../assets/lastfm-paused.svg")
        default:
            return Qt.resolvedUrl("../assets/lastfm.svg")
        }
    }
    readonly property color glyphColor: {
        switch (root.look) {
        case "failed":
            return root.uiPalette.negative
        case "paused":
        case "notScrobbled":
            return root.uiPalette.textTertiary
        default:
            return root.uiPalette.textSecondary
        }
    }

    function togglePaused() {
        root.uiBridge.setLastFmScrobblingPaused(!root.paused)
    }

    // From the keyboard the menu opens in the window, above the status bar
    // and on the slot's right edge (under the slot, it was under the bar
    // and out of the window). It is an item of the window then: Wayland's
    // compositor places a window popup under its anchor wherever that is
    // in the window.
    function openMenu() {
        menu.popupType = Popup.Item
        menu.popup(keyboardMenuAnchor, 0, 0)
    }

    function openMenuAt(x, y) {
        menu.popupType = Popup.Window
        menu.popupAt(root, x, y)
    }

    // Where that menu's top left is: it follows the menu's size, which
    // Breeze gives it from its items as they show. It ends as far above the
    // status bar as the bar's tooltips and Recent Issues do (4 px above it,
    // its shadow met the bar's seam).
    Item {
        id: keyboardMenuAnchor
        visible: false
        x: root.width - menu.width
        y: -root.roomToBarTop - menu.height - root.toolTipClearance
    }

    objectName: "scrobbleIndicator"
    // It appears when a track becomes eligible and leaves on its scrobble,
    // with no fade.
    visible: root.occupied
    implicitWidth: leftPadding + slotRow.implicitWidth + rightPadding
    // The block's height, or a little more than its words, or than the
    // glyph and its bar inside the focus ring.
    implicitHeight: Math.max(root.blockHeight, Math.round(slotLabel.implicitHeight) + 4,
        root.minimumBlockHeight)
    // The bar and the glyph 2 px clear of the focus ring at the sides too
    // (1 px, the ring ran against the bar's ends).
    leftPadding: root.labelText.length > 0 ? 6 : root.focusRingWidth + root.focusRingClearance
    rightPadding: root.focusRingWidth + root.focusRingClearance
    // The box from the ink, with the same clear space before it.
    leftInset: root.emptyRoom
    // The pointer reaches the slot where its box is.
    containmentMask: slotBackground
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    focusPolicy: Qt.TabFocus
    Accessible.role: Accessible.Button
    Accessible.name: root.stateText
    Accessible.description: [root.recoveryText, root.paused
        ? I18n.i18nc("@info", "Press to resume scrobbling.")
        : I18n.i18nc("@info", "Press to pause scrobbling.")].filter(line => line.length > 0).join(" ")

    // How far above the status bar the tooltip ends, as the bar's other
    // items' do: the status bar sets it.
    property int toolTipClearance: 6

    // Keyboard focus shows the same tooltip as hover. Its text as it is
    // (Last.fm's reasons are in some), over the status bar.
    Components.PlainToolTip {
        objectName: "scrobbleIndicatorToolTip"
        // Centred over the box.
        x: Math.round(root.leftInset + (root.width - root.leftInset - root.rightInset - width) / 2)
        y: -root.roomToBarTop - height - root.toolTipClearance
        message: root.toolTipText
        visible: (root.hovered || root.visualFocus) && !menu.visible && root.toolTipText.length > 0
        delay: Kirigami.Units.toolTipDelay
    }

    onClicked: root.togglePaused()
    // Space presses the focused slot rather than playing or pausing; keys
    // with modifiers stay the shortcuts'.
    Keys.onShortcutOverride: function(event) {
        event.accepted = KeyUtils.isPlainSpace(event)
    }
    Keys.onReturnPressed: root.togglePaused()
    Keys.onEnterPressed: root.togglePaused()
    Keys.onMenuPressed: root.openMenu()
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
            root.openMenu()
            event.accepted = true
        }
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: function(eventPoint) { root.openMenuAt(eventPoint.position.x, eventPoint.position.y) }
    }

    Components.AppMenu {
        id: menu
        objectName: "scrobbleIndicatorMenu"

        Components.AppMenuItem {
            objectName: "scrobbleIndicatorPauseItem"
            text: I18n.i18nc("@action:inmenu", "Pause Scrobbling")
            checkable: true
            checked: root.paused
            onTriggered: root.uiBridge.setLastFmScrobblingPaused(checked)
        }
        Components.AppMenuItem {
            objectName: "scrobbleIndicatorSettingsItem"
            text: I18n.i18nc("@action:inmenu", "Last.fm Settings…")
            // No glyph: its words line up with Pause Scrobbling's after the
            // check box's column (Breeze gives a glyph a column of its own
            // beside the check box's, so the two items' words were
            // staggered).
            onTriggered: root.settingsRequested()
        }
    }

    background: Rectangle {
        id: slotBackground
        objectName: "scrobbleIndicatorBackground"
        radius: 3
        color: root.down
            ? root.uiPalette.pressed
            : (root.hovered ? root.uiPalette.hover : "transparent")
        border.width: root.visualFocus ? root.focusRingWidth : 0
        border.color: root.uiPalette.focusRing

        Behavior on color {
            enabled: Kirigami.Units.shortDuration > 0
            ColorAnimation {
                duration: Kirigami.Units.shortDuration
                easing.type: Easing.OutCubic
            }
        }
    }

    contentItem: Item {
        implicitWidth: slotRow.implicitWidth
        implicitHeight: slotRow.implicitHeight

        Row {
            id: slotRow
            height: parent.height
            // The words and the bar's room never show together.
            spacing: root.labelText.length > 0 ? Kirigami.Units.largeSpacing : root.barGap

            Label {
                id: slotLabel
                objectName: "scrobbleIndicatorLabel"
                anchors.verticalCenter: parent.verticalCenter
                visible: text.length > 0
                textFormat: Text.PlainText
                text: root.labelText
                font.pointSize: root.uiPalette.smallPointSize
                font.features: root.uiPalette.tabularFigures
                // In its glyph's tone: scrobbles waiting in the secondary
                // text, a step below a failure in the text colour.
                color: root.look === "queued" ? root.uiPalette.textSecondary : root.uiPalette.text
                Accessible.ignored: true
            }

            // The bar's room, before the glyph whenever there are no words,
            // so the slot keeps one width.
            Item {
                id: barRoom
                objectName: "scrobbleIndicatorBarRoom"
                visible: root.labelText.length === 0
                width: root.troughWidth
                height: glyphBox.height

                // The whole the listening is a share of, centred on the
                // glyph's ink: framed, the view inside.
                Rectangle {
                    objectName: "scrobbleIndicatorTrough"
                    y: glyphBox.y + root.barY
                    width: root.troughWidth
                    height: root.troughHeight
                    radius: height / 2
                    visible: root.barShown
                    color: root.troughColor
                    border.width: root.troughFrame
                    border.color: root.troughFrameColor

                    // The listening done, from the left, inside the frame.
                    Rectangle {
                        objectName: "scrobbleIndicatorBar"
                        x: root.troughFrame
                        y: root.troughFrame
                        width: root.barLength
                        height: root.barHeight
                        radius: height / 2
                        visible: width > 0
                        color: root.barColor
                    }
                }

                // A play that ended short: the stop square, its gap before
                // the glyph, centred on the glyph's ink.
                Rectangle {
                    objectName: "scrobbleIndicatorStopMark"
                    x: barRoom.width + root.barGap - root.stopMarkGap - width
                    y: glyphBox.y + root.inkTop + (root.unitHeight - height) / 2
                    width: root.stopMarkSize
                    height: root.stopMarkSize
                    visible: root.stopMarkShown
                    color: root.uiPalette.textTertiary
                }
            }

            // The glyph's cell, its ink centred on the slot on whole
            // pixels.
            Item {
                id: glyphBox
                objectName: "scrobbleIndicatorBox"
                y: Math.round((parent.height - root.unitHeight) / 2) - root.inkTop
                width: root.glyphSize
                height: root.glyphSize

                Kirigami.Icon {
                    objectName: "scrobbleIndicatorGlyph"
                    width: root.glyphSize
                    height: width
                    // At its size, not rounded down to a theme icon size.
                    roundToIconSize: false
                    source: root.glyphSource
                    color: root.glyphColor
                    isMask: true
                }

                // Paused: the strike, apart from the letters it crosses.
                Kirigami.Icon {
                    objectName: "scrobbleIndicatorStrike"
                    visible: root.look === "paused"
                    width: root.glyphSize
                    height: width
                    roundToIconSize: false
                    source: Qt.resolvedUrl("../assets/lastfm-strike.svg")
                    color: root.uiPalette.text
                    isMask: true
                }
            }
        }
    }
}
