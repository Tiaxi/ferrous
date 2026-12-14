// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Shapes
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../logic/ColorUtils.js" as ColorUtils
import "../logic/ErrorUtils.js" as ErrorUtils
import "../logic/FormatUtils.js" as FormatUtils
import "../logic/KeyUtils.js" as KeyUtils
import "../components" as Components

// The status bar (#373): 24 px of chrome with 12 px text, taller with a
// larger font. On the left the playback state, repeat and shuffle, and the
// track's format; on the right the library scan, the Last.fm slot and the
// issues. Groups are 16 px apart, more with a larger font, with middle
// dots only inside a group and no dividers.
// An error has one treatment here (it had three: red semibold words for a
// stopped engine, plain words for one not running, and a glyph with words
// for the issues and a failed scrobble): its words in the text colour
// beside a 16 px glyph in the negative colour. Severity has one shape and
// one colour wherever an issue shows: an error's ring with a cross in the
// negative colour, a warning's triangle in the secondary one.
ToolBar {
    id: root

    required property var uiBridge
    required property var uiPalette
    required property bool themeIsDark
    // The app's ErrorController; the status bar shows how many issues it
    // keeps, and stands out until the user has seen the newest.
    property var errorController: null
    // Whether the recent issues are open: the issues button shows it.
    property bool issuesOpen: false
    // Whether Edit Tags is loading the tags it opens on, and is not
    // showing yet: it shows once they have loaded. A screen reader hears
    // it start, the focus staying in the main window.
    property bool tagLoadPending: false
    onTagLoadPendingChanged: {
        if (root.tagLoadPending) {
            tagLoadLabel.Accessible.announce(tagLoadLabel.text)
        }
    }
    // Where the bar cannot hold both, the scan steps aside for the load
    // while it lasts, a few seconds: the load is what the user has just
    // asked for, and the scan goes on behind it (at 24 pt in a 1000 px
    // window, with repeat and shuffle on, the two ran past the bar's end).
    // Measured from the other groups, the format at its least.
    readonly property bool scanGivesWayToTagLoad: {
        if (!root.tagLoadPending || !root.scanning) {
            return false
        }
        let needed = Math.ceil(scanGroup.implicitWidth) + leadingGroups.Layout.minimumWidth
        let shown = 2
        for (let i = 0; i < statusRow.children.length; ++i) {
            const item = statusRow.children[i]
            // The scan's own visibility follows from this: not read.
            if (item === scanGroup || item === leadingGroups || !item.visible) {
                continue
            }
            needed += Math.ceil(item.implicitWidth)
            ++shown
        }
        return needed + (shown - 1) * statusRow.spacing > statusRow.width
    }

    // The Last.fm slot asked for the Last.fm preferences.
    signal lastFmSettingsRequested()

    // The narrow window's status bar: the scan without its folder and bar.
    // The format group goes by the room it has instead.
    readonly property bool narrow: root.width < 1200

    // The bar under its 1 px seam: 24 px, or the small text's line and 4 px
    // above and below it, growing with the font as the glyphs do, when that
    // is more, or the Last.fm glyph clear of the slot's focus ring, with
    // 1 px above and below, at a font where that is more. (A fixed 8 px
    // left the descenders of a 24 pt line 2 or 3 px from the window's
    // bottom edge.)
    readonly property real barHeight: Math.max(24,
        Math.round(smallMetrics.height) + root.uiPalette.scaledSize(8),
        scrobbleIndicator.minimumBlockHeight + 2)

    implicitHeight: root.topPadding + root.barHeight
    leftPadding: 12
    rightPadding: 6
    topPadding: 1
    bottomPadding: 0

    // Chrome, with the last of the main window's four seams along its top.
    background: Rectangle {
        color: root.uiPalette.chrome
        Rectangle {
            objectName: "statusBarSeam"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 1
            color: root.uiPalette.chromeLine
        }
    }

    readonly property int errorCount: root.errorController ? root.errorController.count : 0
    // New until the user has seen them in the history.
    readonly property int unseenErrorCount: root.errorController
        ? Math.max(0, Number(root.errorController.unseenCount) || 0)
        : 0
    readonly property bool hasUnseenError: root.unseenErrorCount > 0
    // Whether an error, rather than warnings alone, is among the new
    // issues.
    readonly property bool unseenIncludesError: root.errorController
        ? (Number(root.errorController.unseenErrorCount) || 0) > 0
        : false
    // The one new issue, while there is exactly one, or null.
    readonly property var onlyUnseenEntry: {
        if (!root.errorController || root.unseenErrorCount !== 1) {
            return null
        }
        root.errorController.revision
        const entries = root.errorController.entries
        for (let i = 0; i < entries.count; ++i) {
            const entry = entries.get(i)
            if (entry.unseen) {
                return entry
            }
        }
        return null
    }
    // Whether that one new issue is the playing file's early end, which the
    // seek bar marks at the cut: a playback warning about the current track
    // (file_ends_early in src/frontend_bridge/events.rs) while the bridge
    // says the track ends early. The issues button then names it rather
    // than counting it, so the mark and the button read as one issue.
    readonly property bool currentFileEndsEarlyAlone: {
        const entry = root.onlyUnseenEntry
        const path = root.uiBridge.currentTrackPath || ""
        return entry !== null && root.uiBridge.waveformEndsEarly === true && path.length > 0
            && entry.category === ErrorUtils.CategoryPlayback
            && entry.severity === ErrorUtils.SeverityWarning
            && !entry.failedToPlay && entry.subject === path
    }
    // Where that file ends, in seconds, as the seek bar marks it, or -1:
    // the bridge tells it of the current track with that track's length.
    readonly property real endsEarlySeconds: {
        const seconds = Number(root.uiBridge.waveformCoverageSeconds)
        return root.uiBridge.waveformEndsEarly === true && Number(root.uiBridge.durationSeconds) > 0
            && isFinite(seconds) && seconds > 0 ? seconds : -1
    }
    readonly property url errorGlyph: Qt.resolvedUrl("../assets/status-error.svg")
    readonly property string backendFailure: root.uiBridge.backendFailure || ""
    readonly property bool backendStopped: root.backendFailure.length > 0
    readonly property bool isDisconnected: !root.uiBridge.connected && !root.backendStopped
    readonly property bool showTrackSections: !root.isDisconnected && !root.backendStopped
    readonly property string playbackState: root.uiBridge.playbackState || "Stopped"
    // Whether a track is loaded: playing, paused, or stopped with the
    // engine keeping it current, which it does until the queue is empty
    // (as the transport tells a stopped track from none).
    readonly property bool trackLoaded: root.playbackState !== "Stopped"
        || (Number(root.uiBridge.queueLength) > 0 && (root.uiBridge.currentTrackPath || "").length > 0)

    readonly property string channelText: (root.uiBridge.currentTrackChannelLayoutText || "").trim()
    readonly property var tracks: root.uiBridge.audioTracks || []
    readonly property var soundtrack: root.uiBridge.audioTrack > 0
        ? root.tracks[root.uiBridge.audioTrack - 1] : root.tracks.find(track => track.preferred)
    readonly property bool canSelectTrack: root.tracks.length > 1 || !!root.uiBridge.moggLayoutAvailable
    readonly property string trackLabel: !root.soundtrack ? root.channelText
        : [FormatUtils.audioTrackName(root.soundtrack), root.channelText].filter(Boolean).join(FormatUtils.fieldSeparator)
    readonly property string formatLabel: (root.uiBridge.currentTrackFormatLabel || "").trim()
    readonly property string bitDepthSampleRateText: FormatUtils.formatBitDepthSampleRateText(
        root.uiBridge.currentTrackBitDepth, root.uiBridge.currentTrackSampleRateHz)
    readonly property int bitrateKbps: {
        const v = Number(root.uiBridge.currentTrackCurrentBitrateKbps)
        return isFinite(v) && v > 0 ? Math.round(v) : 0
    }
    // The gain ReplayGain applies to the current track, once its audio
    // plays: a BinaryBridgeCodec::ReplayGainSource, 0 for none, as while
    // ReplayGain is off. Nothing while stopped.
    readonly property int replayGainSource: root.playbackState === "Stopped"
        ? 0 : Number(root.uiBridge.replayGainSource || 0)
    // "ReplayGain −6.4 dB": what the track plays at.
    readonly property string replayGainText: root.replayGainSource > 0
        ? I18n.i18nc("@info:status %1 is a gain such as −6.4 dB", "ReplayGain %1",
            FormatUtils.formatGainDb(root.uiBridge.replayGainAppliedDb))
        : ""
    // The format's tooltip: how the gain was reached, a fact a line, each
    // "Label: value" short enough for the style's tooltip width (it broke
    // "…shuffle picked the / track" and the preamp onto lines of their
    // own). The applied gain, what the track plays at, only where the
    // preamp or the peak made it other than the gain's line under it: the
    // tooltip said the same number twice, under the bar's, or, where the
    // bar doesn't show it, as "Applied gain" over the tag's. The preamp
    // only when it adds something. Nothing while ReplayGain applies none.
    readonly property string replayGainToolTipText: {
        if (root.replayGainSource <= 0) {
            return ""
        }
        const applied = FormatUtils.formatGainDb(root.uiBridge.replayGainAppliedDb)
        const gain = FormatUtils.formatGainDb(root.uiBridge.replayGainSourceDb)
        const preampDb = Number(root.uiBridge.replayGainAppliedPreampDb)
        const hasPreamp = Math.round((isFinite(preampDb) ? preampDb : 0) * 10) !== 0
        const limited = root.uiBridge.replayGainPeakLimited === true
        const lines = []
        if (hasPreamp || limited || applied !== gain) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain: the gain the track plays at; %1 is a gain "
                + "such as −6.4 dB", "Applied gain: %1", applied))
        }
        switch (root.replayGainSource) {
        case 1:
        case 3:
            lines.push(I18n.i18nc("@info:tooltip ReplayGain: the file's track gain tag; %1 is a gain "
                + "such as −6.4 dB", "Track gain: %1", gain))
            break
        case 2:
            lines.push(I18n.i18nc("@info:tooltip ReplayGain: the file's album gain tag; %1 is a gain "
                + "such as −6.4 dB", "Album gain: %1", gain))
            break
        default:
            // The gain set for files without the gain the mode takes, by
            // the name of its setting on Configure's Playback page, as the
            // tags' gains are named: also a file with an album gain alone in
            // Track gain mode. The line under it says what the file lacks
            // (it named the setting "Files without gain tags", over "The
            // file has no gain tags").
            lines.push(I18n.i18nc("@info:tooltip ReplayGain for a file without the gain tag the mode takes; "
                + "the setting \"Fallback gain\"; %1 is a gain such as −6.4 dB",
                "Fallback gain: %1", gain))
        }
        // A BinaryBridgeCodec::ReplayGainChoice: 0 in the modes other than
        // Auto. Auto takes the album gain unless shuffle picked the track:
        // the gain it chose and why, the two in the same plain words (they
        // read "…for a shuffled track" and "…, no shuffle pick"), short
        // enough for a line of the style's tooltip.
        const auto = Number(root.uiBridge.replayGainAuto || 0)
        switch (auto) {
        case 1:
            lines.push(I18n.i18nc("@info:tooltip ReplayGain Auto mode: it chose the track gain because shuffle "
                + "picked the track", "Auto: track gain, as shuffle picked it"))
            break
        case 2:
            lines.push(I18n.i18nc("@info:tooltip ReplayGain Auto mode: it chose the album gain because shuffle "
                + "didn't pick the track", "Auto: album gain, as shuffle didn’t pick it"))
            break
        }
        // Why the file takes another gain than the tag the mode chose, a
        // fact of the file's: the fallback gain's line says only the
        // setting's name. Where the track gain was chosen, by
        // Auto or by the mode (a BinaryBridgeCodec::ReplayGainMode, 1 for
        // Track and 2 for Album), the file has none, and perhaps an album
        // gain; where the album gain was, it has neither.
        const choice = auto !== 0 ? auto : Number(root.uiBridge.replayGainMode || 0)
        if (root.replayGainSource === 3) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain with album gain chosen, for a file without "
                + "an album gain", "The file has no album gain"))
        } else if (root.replayGainSource === 4 && choice === 1) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain with track gain chosen, for a file without "
                + "a track gain", "The file has no track gain"))
        } else if (root.replayGainSource === 4 && choice === 2) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain with album gain chosen, for a file without "
                + "a track or an album gain", "The file has no gain tags"))
        }
        if (hasPreamp) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain; %1 is a gain such as −6.4 dB", "Preamp: %1",
                FormatUtils.formatGainDb(preampDb)))
        }
        if (limited) {
            lines.push(I18n.i18nc("@info:tooltip ReplayGain: why the applied gain is lower than the tag's "
                + "and the preamp's", "Lowered so the peak doesn’t clip"))
        }
        return lines.join("\n")
    }
    // The format, then the ReplayGain while the status bar shows it: of
    // these the format group shows as many as fit, from the start.
    readonly property var formatParts: root.replayGainText.length > 0
            && root.uiBridge.showReplayGainInStatusBar !== false
        ? root.trackFormatParts.concat([root.replayGainText])
        : root.trackFormatParts
    // "FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps". Nothing while
    // stopped.
    readonly property var trackFormatParts: {
        if (root.playbackState === "Stopped") {
            return []
        }
        const parts = []
        if (root.formatLabel.length > 0) {
            parts.push(root.formatLabel)
        }
        if (root.bitDepthSampleRateText.length > 0) {
            parts.push(root.bitDepthSampleRateText)
        }
        if (root.trackLabel.length > 0) {
            parts.push(root.trackLabel)
        }
        if (root.bitrateKbps > 0) {
            parts.push(root.bitrateText(root.bitrateKbps))
        }
        return parts
    }

    function bitrateText(kbps) {
        return I18n.i18nc("@info:status bitrate", "%1 kbps", kbps)
    }
    // The room a bitrate keeps, in tabular figures: that of the most digits
    // the track's bitrate has had, and at least three. The bitrate changes
    // as the track plays, and its digits held for the track keep the modes
    // after it still while a lossless one goes over 1,000 kbps and back;
    // a new track starts again from the digits of its bitrate as it is.
    // (The room of four digits for every track left some 15 px after
    // "514 kbps", so the groups stood 20, 33 and 20 px apart.)
    readonly property real bitrateRoom: Math.ceil(bitrateMetrics.advanceWidth)
    property int bitrateDigits: 3
    readonly property string bitrateTrack: root.uiBridge.currentTrackPath || ""
    function bitrateDigitsOf(kbps) {
        return Math.max(3, String(kbps).length)
    }
    onBitrateTrackChanged: root.bitrateDigits = root.bitrateDigitsOf(root.bitrateKbps)
    onBitrateKbpsChanged: root.bitrateDigits = Math.max(root.bitrateDigits, root.bitrateDigitsOf(root.bitrateKbps))
    Component.onCompleted: root.bitrateDigits = root.bitrateDigitsOf(root.bitrateKbps)

    readonly property bool scanning: root.uiBridge.libraryScanInProgress === true
    readonly property int scanProcessed: Math.max(0, Number(root.uiBridge.libraryScanProcessed) || 0)
    // The files the scan will have processed when it ends: more than those
    // processed while work remains. A scan that cannot tell, as the first
    // scan of a folder, shows a busy bar and its count instead.
    readonly property int scanTotal: {
        const total = Number(root.uiBridge.libraryScanTotal)
        return isFinite(total) && total > 0 ? Math.max(root.scanProcessed, total) : -1
    }
    readonly property bool scanTotalKnown: root.scanTotal > 0
    // The folder being scanned, by name: known when the library has one.
    readonly property string scanFolderName: {
        const entries = root.uiBridge.libraryRootEntries || []
        if (entries.length !== 1) {
            return ""
        }
        const entry = entries[0]
        const name = String(entry.name || "").trim()
        return name.length > 0 ? name : FormatUtils.basenameFromPath(String(entry.path || ""))
    }
    // The share of the files to scan that are scanned, in whole percent,
    // rounded down: 100 only once the scan is done.
    readonly property int scanPercent: root.scanTotalKnown
        ? Math.floor(Math.min(1, root.scanProcessed / root.scanTotal) * 100)
        : 0
    // The scan's progress beside its label: its percent once it has a
    // total, and the files scanned so far until then. The files to scan
    // and those scanned are in the tooltip.
    readonly property string scanCountText: root.scanTotalKnown
        ? root.percentText(root.scanPercent)
        : root.scanProcessed > 0
            ? root.scannedFilesText(root.scanProcessed)
            : ""

    // The widest count of files scanned with as many digits as the count,
    // and at least three: 999, 9,999, 99,999 and so on. The count only
    // grows through a scan, so the room it keeps after the words grows at
    // 1,000 and 10,000 files and never shrinks while the scan goes on
    // (the room of "99,999 files" from the first file left a hole of some
    // 30 px after "57 files").
    readonly property int scanCountReserve: Math.pow(10, Math.max(3, String(root.scanProcessed).length)) - 1

    // The files scanned so far, as the scan without a total counts them:
    // "412 files".
    function scannedFilesText(count) {
        return I18n.i18ncp("@info:status %2 is the files scanned so far", "%2 file", "%2 files",
            count, root.formatCount(count))
    }

    // A percent as the status bar shows it: "42%".
    function percentText(percent) {
        return I18n.i18nc("@info:status percent of the library scanned", "%1%", percent)
    }

    // A count with the locale's digit grouping: "1,204".
    function formatCount(count) {
        return Number(count).toLocaleString(Qt.locale(), "f", 0)
    }

    // The bridge's playback state is a code, not text to show. With no
    // track loaded, nothing: the now-playing panel says "Nothing playing"
    // in the same column, and "Stopped" said that state in other words.
    // "Stopped" is left to a loaded track that is stopped, as the queue
    // and the transport show it.
    function playbackStateText(state) {
        switch (state) {
        case "Playing":
            return root.playingText
        case "Paused":
            return root.pausedText
        default:
            return root.trackLoaded ? root.stoppedText : ""
        }
    }
    readonly property string playingText: I18n.i18nc("@info:status playback state", "Playing")
    readonly property string pausedText: I18n.i18nc("@info:status playback state", "Paused")
    readonly property string stoppedText: I18n.i18nc("@info:status playback state", "Stopped")

    FontMetrics {
        id: smallMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
    }

    TextMetrics {
        id: bitrateMetrics
        font.family: root.uiPalette.baseFont.family
        font.pointSize: root.uiPalette.smallPointSize
        font.features: root.uiPalette.tabularFigures
        // As a number of the held digits, which is written as a bitrate
        // is.
        text: root.bitrateText(Math.pow(10, root.bitrateDigits) - 1)
    }

    // A 12 px label of the status bar.
    component StatusLabel: Label {
        textFormat: Text.PlainText
        font.pointSize: root.uiPalette.smallPointSize
        font.features: root.uiPalette.tabularFigures
        color: root.uiPalette.textSecondary
        elide: Text.ElideRight
    }

    // An error's glyph, and Repeat's and Shuffle's: 16 px, as the Last.fm
    // slot's, the size Breeze draws the modes for (at 14 px their lines
    // were soft).
    readonly property int smallGlyphSize: Kirigami.Units.iconSizes.small
    readonly property int errorGlyphSize: root.smallGlyphSize

    // A glyph of the status bar: a theme icon drawn in `color`, `size` at
    // the default font and larger with a larger one, at that size rather
    // than rounded down to a theme icon size.

    // How far above the status bar's seam every tooltip of its items ends:
    // one line for all of them, as Recent Issues stands off it (the engine's
    // tooltip floated over it, the others sat on it).
    readonly property int toolTipClearance: Kirigami.Units.smallSpacing + 2

    // The room between two groups: 16 px, growing with the font as the
    // text does, so that it stays wider than a middle dot between two
    // parts of a group (a fixed 16 px at 24 pt was narrower than that, and
    // "Playing" read as the format's first part).
    readonly property int groupGap: root.uiPalette.scaledSize(16)
    // The room inside a group, between a glyph and its words and between
    // the scan's words, bar and count: 6 px, growing with the font as the
    // glyphs and the words do (a fixed 6 px at 24 pt pressed the words
    // against a 38 px glyph and the scan's 173 px bar).
    readonly property int itemGap: root.uiPalette.scaledSize(6)

    // A tooltip of one of the bar's items, `owner`, a child of its row: its
    // text as it is, never as markup (a folder's name or Last.fm's words
    // are in some), centred over the item and clear of the bar.
    component StatusToolTip: Components.PlainToolTip {
        required property Item owner
        y: -(root.contentItem.y + owner.y) - height - root.toolTipClearance
        delay: Kirigami.Units.toolTipDelay
    }

    component StatusGlyph: Kirigami.Icon {
        property int size: 14
        implicitWidth: root.uiPalette.scaledSize(size)
        implicitHeight: root.uiPalette.scaledSize(size)
        roundToIconSize: false
        color: root.uiPalette.textSecondary
        isMask: true
    }

    contentItem: RowLayout {
        id: statusRow
        spacing: root.groupGap

        // The playback engine, the app's backend, has stopped with a
        // failure, or has not started or has stopped without one to report:
        // an error, in the user's words, with why and what to do in the
        // tooltip. The glyph and the words are one: the pointer over either
        // shows the tooltip (over the glyph it showed none), and keyboard
        // focus shows it too, in the status bar's focus ring, 6 px outside
        // them as the issues button's is.
        Control {
            id: engineError
            objectName: "statusBarEngineError"
            visible: root.backendStopped || root.isDisconnected
            Layout.alignment: Qt.AlignVCenter
            implicitHeight: root.barHeight - 2
            // None of the style's padding: the glyph where the playback
            // state's is, and the ring outside them.
            leftPadding: 0
            rightPadding: 0
            topPadding: 0
            bottomPadding: 0
            leftInset: -6
            rightInset: -6
            hoverEnabled: true
            focusPolicy: Qt.TabFocus
            readonly property string text: root.backendStopped
                ? I18n.i18nc("@info:status", "Playback engine stopped")
                : I18n.i18nc("@info:status", "Playback engine not running")
            // Why it stopped, in the backend's words, or what to do.
            readonly property string toolTipText: root.backendStopped
                ? root.backendFailure
                : I18n.i18nc("@info:tooltip",
                    "Ferrous can't play music until its playback engine runs. Restart Ferrous to try again.")
            Accessible.role: Accessible.StaticText
            Accessible.name: engineError.text
            Accessible.description: engineError.toolTipText

            StatusToolTip {
                objectName: "statusBarEngineErrorToolTip"
                owner: engineError
                message: engineError.toolTipText
                visible: (engineError.hovered || engineError.visualFocus) && engineError.toolTipText.length > 0
            }

            background: Rectangle {
                objectName: "statusBarEngineErrorBackground"
                radius: 3
                color: "transparent"
                border.width: engineError.visualFocus ? 2 : 0
                border.color: root.uiPalette.focusRing
            }

            contentItem: Item {
                implicitWidth: engineErrorRow.implicitWidth
                implicitHeight: engineErrorRow.implicitHeight

                Row {
                    id: engineErrorRow
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: root.itemGap

                    StatusGlyph {
                        objectName: "statusBarEngineErrorGlyph"
                        anchors.verticalCenter: parent.verticalCenter
                        size: root.errorGlyphSize
                        source: root.errorGlyph
                        color: root.uiPalette.negative
                    }

                    StatusLabel {
                        objectName: "statusBarBackendStoppedLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: root.backendStopped
                        text: I18n.i18nc("@info:status", "Playback engine stopped")
                        color: root.uiPalette.text
                        Accessible.ignored: true
                    }

                    StatusLabel {
                        objectName: "statusBarDisconnectedLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: root.isDisconnected
                        text: I18n.i18nc("@info:status", "Playback engine not running")
                        color: root.uiPalette.text
                        Accessible.ignored: true
                    }
                }
            }
        }

        // The neutral playback state: the play, pause or stop glyph and the
        // word, which starts at the same place in every state with a track,
        // both in the secondary text, as the format beside them: a routine
        // state, which the transport shows too, so that the text colour and
        // the negative one in the bar mean trouble only ("Playing" in the
        // text colour was the bar's loudest word). With no track, the slot
        // is empty: the now-playing panel above says "Nothing playing" (the
        // bar said it too, in the same column). It keeps the room of its
        // widest state in every state, so the groups after it stand still
        // as a track loads and as it plays, pauses and stops (each word's
        // own width moved them by a few pixels).
        Item {
            id: playbackStateSlot
            objectName: "statusBarPlaybackState"
            visible: root.showTrackSections
            Layout.alignment: Qt.AlignVCenter
            // The glyph, the gap and the widest of the words, in whole
            // pixels: what the groups after it measure it by too. In the
            // font as it is: advanceWidth() alone tells no binding that the
            // font it measures in has changed.
            implicitWidth: playbackGlyph.implicitWidth + playbackStateRow.spacing
                + (playbackStateMetrics.font
                    ? Math.ceil(Math.max(playbackStateMetrics.advanceWidth(root.playingText),
                        playbackStateMetrics.advanceWidth(root.pausedText),
                        playbackStateMetrics.advanceWidth(root.stoppedText)))
                    : 0)
            implicitHeight: playbackStateRow.implicitHeight

            FontMetrics {
                id: playbackStateMetrics
                font: playbackStateLabel.font
            }

            Row {
                id: playbackStateRow
                anchors.verticalCenter: parent.verticalCenter
                spacing: root.itemGap

                StatusGlyph {
                    id: playbackGlyph
                    objectName: "statusBarPlaybackGlyph"
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.trackLoaded
                    size: 11
                    source: root.playbackState === "Playing" ? "media-playback-start"
                        : (root.playbackState === "Paused" ? "media-playback-pause" : "media-playback-stop")
                }

                StatusLabel {
                    id: playbackStateLabel
                    objectName: "statusBarPlaybackStateLabel"
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.trackLoaded
                    text: root.playbackStateText(root.playbackState)
                }
            }
        }

        // The format, then repeat and shuffle, and the bar's free room after
        // them: the format keeps one x as the modes toggle (after them, it
        // jumped some 210 px). Not a layout: the format is as wide as the
        // parts of it that fit the room the modes leave, so that they
        // follow what it shows, and a layout would feed that back into the
        // room.
        Item {
            id: leadingGroups
            Layout.fillWidth: true
            Layout.fillHeight: true
            // Keep the layout independent of which words fit. If even the
            // stop glyph won't fit beside Repeat and Shuffle, give the
            // cancellable action their place until this play ends.
            readonly property real modesWidth: modesRow.active ? Math.ceil(modesRow.implicitWidth) : 0
            readonly property real beforeStop: modesRow.visible
                ? modesWidth + (stopAfterCurrent.visible ? root.groupGap : 0) : 0
            Layout.preferredWidth: formatGroup.wholeWidth + modesWidth
                + (stopAfterCurrent.visible ? stopAfterCurrent.fullWidth + (modesRow.active ? root.groupGap : 0) : 0)
                + (modesRow.active || stopAfterCurrent.visible ? leadingGroups.modesGap : 0)
            Layout.minimumWidth: Math.max(modesWidth, stopAfterCurrent.visible ? stopGlyph.implicitWidth : 0)
            readonly property real modesGap: root.formatParts.length > 0 ? root.groupGap : 0
            readonly property real modesRoom: modesRow.visible || stopAfterCurrent.visible
                ? leadingGroups.beforeStop + (stopAfterCurrent.visible ? stopAfterCurrent.width : 0)
                    + leadingGroups.modesGap : 0

            // The format group: "FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps".
            // It shows as many of its parts as fit whole in the room the
            // modes leave, dropping them from the end (it went by the
            // window's width, and showed "FLAC" alone with most of the bar
            // empty), and is as wide as those. A bitrate has the room of
            // the most digits it has had in the track, so that one that
            // changes doesn't move the ReplayGain or the modes after it.
            // It takes keyboard focus while a track plays and focus shows
            // something the bar doesn't, the ReplayGain's tooltip or parts
            // left out for width, in the status bar's focus ring 6 px
            // outside it as the issues button's is, and shows its tooltip
            // then too, and it gives the format and the gain with its
            // tooltip's words to accessibility, however much of them the
            // bar shows: from the keyboard the ReplayGain's tooltip could
            // not be read at all, nor, shown only there, the gain. The
            // format alone and whole is text Tab passes by (a stop that
            // showed and did nothing more). Hidden, and so out of the focus
            // chain, while stopped.
            Control {
                id: formatGroup
                objectName: "statusBarFormat"
                visible: root.showTrackSections
                    && (root.trackFormatParts.length > 0 || root.replayGainToolTipText.length > 0)
                height: parent.height
                width: formatGroup.shownCount < root.formatParts.length
                    ? (formatGroup.shownCount > 0 ? formatGroup.partEnds[formatGroup.shownCount - 1] : 0)
                    : Math.min(formatGroup.wholeWidth, formatGroup.room)
                // None of the style's padding: the parts where they were,
                // and the ring outside them.
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                leftInset: -6
                rightInset: -6
                // The ring as tall as the issues button's, centred in the bar.
                topInset: 1
                bottomInset: 1
                // The tooltip: the whole format where the bar leaves parts
                // of it out, and the ReplayGain, which says the gain. What
                // keyboard focus shows more than the bar does, and with
                // nothing, no stop.
                readonly property string toolTipText: [
                    formatGroup.shownCount < root.trackFormatParts.length || root.soundtrack
                        ? root.trackFormatParts.join(FormatUtils.fieldSeparator) : "",
                    root.uiBridge.moggLayoutAvailable ? I18n.i18nc("@info:tooltip", "Right-click to choose the MOGG channel layout.")
                        : root.canSelectTrack ? I18n.i18nc("@info:tooltip", "Right-click to select an audio track.") : "",
                    root.replayGainToolTipText
                ].filter(line => line.length > 0).join("\n")
                readonly property bool focusRevealsMore: formatGroup.toolTipText.length > 0
                // A stop while it holds focus too, which Qt keeps on an item
                // that has it, until Tab moves on.
                focusPolicy: formatGroup.focusRevealsMore || formatGroup.activeFocus ? Qt.TabFocus : Qt.NoFocus
                Accessible.role: root.canSelectTrack ? Accessible.Button : Accessible.StaticText
                Accessible.onPressAction: openTrackMenu()
                function openTrackMenu() {
                    if (root.canSelectTrack)
                        trackMenu.popupAt(formatGroup, 0, 0)
                }
                Keys.onPressed: event => {
                    if (root.canSelectTrack && (event.key === Qt.Key_Menu
                            || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))) {
                        openTrackMenu()
                        event.accepted = true
                    }
                }
                TapHandler {
                    enabled: root.canSelectTrack
                    acceptedButtons: Qt.RightButton
                    onTapped: point => trackMenu.popupAt(formatGroup, point.position.x, point.position.y)
                }
                Components.AppMenu {
                    id: trackMenu
                    objectName: "statusAudioTrackMenu"
                    readonly property Components.MoggLayoutItems moggLayouts: Components.MoggLayoutItems {
                        uiBridge: root.uiBridge
                        targetMenu: trackMenu
                    }
                    readonly property Components.AudioTrackItems choices: Components.AudioTrackItems {
                        uiBridge: root.uiBridge
                        targetMenu: trackMenu
                    }
                    onCountChanged: if (count === 0) close()
                }
                // The format and the gain, whether the bar shows the gain,
                // shows it only in the tooltip, or has no room for it.
                Accessible.name: (root.replayGainText.length > 0
                    ? root.trackFormatParts.concat([root.replayGainText])
                    : root.trackFormatParts).join(FormatUtils.fieldSeparator)
                Accessible.description: root.replayGainToolTipText
                readonly property real room: Math.max(0, Math.floor(leadingGroups.width - leadingGroups.modesRoom))
                // Where each part ends, after the first with the separator
                // before it, and the bitrate with its room: the parts up to
                // it measured as one, so the gap after them is the group
                // gap the modes keep (each part in whole pixels left up to 7 px
                // more).
                readonly property var partEnds: {
                    const measured = formatGroup.measuredParts
                    return measured.map((part, i) =>
                        formatGroup.widthOf(measured.slice(0, i + 1).join(FormatUtils.fieldSeparator)))
                }
                // The parts with the bitrate as the room it keeps.
                readonly property int bitrateAt: root.bitrateKbps > 0 ? root.trackFormatParts.length - 1 : -1
                readonly property string bitrateRoomText:
                    root.bitrateText(Math.max(root.bitrateKbps, Math.pow(10, root.bitrateDigits) - 1))
                readonly property var fullParts: root.formatParts.map((part, i) =>
                    i === formatGroup.bitrateAt ? formatGroup.bitrateRoomText : part)
                // Keep the full label for layout, the tooltip and accessibility.
                // Drop the title first, then the language, before losing the layout.
                readonly property var displayParts: {
                    const parts = root.formatParts.slice()
                    const at = root.soundtrack ? parts.indexOf(root.trackLabel) : -1
                    if (at >= 0 && root.channelText) {
                        const fits = () => widthOf(parts.slice(0, at + 1).join(FormatUtils.fieldSeparator)) <= room
                        if (!fits())
                            parts[at] = [root.soundtrack.language, root.channelText].filter(Boolean).join(FormatUtils.fieldSeparator)
                        if (!fits())
                            parts[at] = root.channelText
                    }
                    return parts
                }
                readonly property var measuredParts: displayParts.map((part, i) =>
                    i === formatGroup.bitrateAt ? formatGroup.bitrateRoomText : part)
                // The bitrate's label is as wide as that room, its text at
                // the start of it and the room after it, as before the
                // modes: the ReplayGain after it stood a figure further
                // left whenever the bitrate went under 1,000 kbps.
                readonly property real bitrateRoomWidth: formatGroup.bitrateAt >= 0 && formatMetrics.font
                    ? formatMetrics.advanceWidth(formatGroup.bitrateRoomText) : 0
                // All of it, with a bitrate's room also while none is known.
                readonly property real wholeWidth: formatGroup.fullParts.length === 0 ? 0
                    : formatGroup.widthOf(formatGroup.fullParts.join(FormatUtils.fieldSeparator)) + (root.bitrateKbps > 0 ? 0
                        : formatGroup.widthOf(FormatUtils.fieldSeparator) + root.bitrateRoom)
                // In whole pixels of the font as it is: advanceWidth() alone
                // tells no binding that the font it measures in has changed,
                // and the first widths are in the font before the label's.
                function widthOf(text) {
                    return formatMetrics.font ? Math.ceil(formatMetrics.advanceWidth(text)) : 0
                }
                // How many of the parts fit.
                readonly property int shownCount: {
                    const ends = formatGroup.partEnds
                    for (let i = 0; i < ends.length; ++i) {
                        if (ends[i] > formatGroup.room) {
                            return i
                        }
                    }
                    return ends.length
                }
                readonly property var shownParts: formatGroup.displayParts.slice(0, formatGroup.shownCount)
                // Whether the ReplayGain shows as the last of the parts, and
                // where it starts, after its separator, and ends: as the
                // parts are drawn, with the bitrate's room.
                readonly property bool gainShown: root.formatParts.length > root.trackFormatParts.length
                    && formatGroup.shownCount === root.formatParts.length
                readonly property real gainStart: formatGroup.gainShown && root.trackFormatParts.length > 0
                    ? formatGroup.widthOf(formatGroup.measuredParts.slice(0, root.trackFormatParts.length)
                        .join(FormatUtils.fieldSeparator) + FormatUtils.fieldSeparator)
                    : 0
                readonly property real gainEnd: formatGroup.gainShown
                    ? formatGroup.gainStart + formatGroup.widthOf(root.replayGainText) : 0
                readonly property string text: formatGroup.shownParts.join(FormatUtils.fieldSeparator)

                // The ReplayGain over the format, also when the bar has no
                // room for it or shows it only here. Over the gain where it
                // shows, which it explains (over the whole format it stood
                // left of the gain, over the sample rate), and over the
                // format where it doesn't. Keyboard focus shows it too.
                HoverHandler {
                    id: formatHover
                }
                StatusToolTip {
                    objectName: "statusBarFormatToolTip"
                    owner: formatGroup
                    message: formatGroup.toolTipText
                    // Not once the group hides: a hidden item keeps its
                    // focus, and the bridge its gain while the engine is down.
                    visible: formatGroup.visible && (formatHover.hovered || formatGroup.visualFocus)
                        && formatGroup.toolTipText.length > 0
                    x: Math.round((formatGroup.gainShown
                        ? formatGroup.gainStart + formatGroup.gainEnd
                        : formatGroup.width) / 2 - width / 2)
                }

                // The status bar's 12 px label font, with its tabular figures.
                FontMetrics {
                    id: formatMetrics
                    font: formatProbe.font
                }
                StatusLabel {
                    id: formatProbe
                    visible: false
                    Accessible.ignored: true
                }

                background: Rectangle {
                    objectName: "statusBarFormatBackground"
                    radius: 3
                    color: "transparent"
                    border.width: formatGroup.visualFocus ? 2 : 0
                    border.color: root.uiPalette.focusRing
                }

                // The parts clipped, not the ring outside them.
                contentItem: Item {
                    clip: formatRow.implicitWidth > width

                    Row {
                        id: formatRow
                        objectName: "statusBarFormatRow"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: root.showTrackSections

                        Repeater {
                            model: formatGroup.shownParts

                            delegate: Row {
                                required property int index
                                required property string modelData

                                // The headers' separator, a middle dot between
                                // two spaces, at their spacing (a dot
                                // with 6 px either side stood wider than theirs).
                                StatusLabel {
                                    objectName: "statusBarFormatSeparator"
                                    visible: index > 0
                                    text: FormatUtils.fieldSeparator
                                    color: root.uiPalette.textTertiary
                                    Accessible.ignored: true
                                }

                                // The group gives them to accessibility. The
                                // bitrate in the room it keeps.
                                StatusLabel {
                                    textFormat: Text.PlainText
                                    text: modelData
                                    width: index === formatGroup.bitrateAt
                                        ? Math.max(implicitWidth, formatGroup.bitrateRoomWidth)
                                        : implicitWidth
                                    Accessible.ignored: true
                                }
                            }
                        }
                    }
                }
            }

            // Repeat and shuffle, each a glyph and its menu item's words, a
            // group gap after the format and apart; nothing when both are off.
            Row {
                id: modesRow
                objectName: "statusBarRepeatShuffle"
                readonly property bool active: root.showTrackSections && (root.uiBridge.repeatMode === 1
                    || root.uiBridge.repeatMode === 2 || root.uiBridge.shuffleEnabled === true)
                visible: active && (!stopAfterCurrent.visible
                    || leadingGroups.width >= leadingGroups.modesWidth + root.groupGap + stopGlyph.implicitWidth)
                spacing: root.groupGap
                x: formatGroup.width > 0 ? formatGroup.width + leadingGroups.modesGap : 0
                y: Math.round((parent.height - height) / 2)

                Row {
                    visible: root.uiBridge.repeatMode === 1 || root.uiBridge.repeatMode === 2
                    spacing: root.itemGap
                    anchors.verticalCenter: parent.verticalCenter

                    StatusGlyph {
                        objectName: "statusBarRepeatGlyph"
                        anchors.verticalCenter: parent.verticalCenter
                        size: root.smallGlyphSize
                        source: root.uiBridge.repeatMode === 1 ? "media-playlist-repeat-song" : "media-playlist-repeat"
                    }

                    StatusLabel {
                        objectName: "statusBarRepeatLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        // Whole pixels, for Shuffle's glyph after it.
                        width: Math.ceil(implicitWidth)
                        text: root.uiBridge.repeatMode === 1
                            ? I18n.i18nc("@info:status", "Repeat One Track")
                            : I18n.i18nc("@info:status", "Repeat Whole Queue")
                    }
                }

                Row {
                    objectName: "statusBarShuffle"
                    visible: root.uiBridge.shuffleEnabled === true
                    spacing: root.itemGap
                    anchors.verticalCenter: parent.verticalCenter

                    StatusGlyph {
                        objectName: "statusBarShuffleGlyph"
                        anchors.verticalCenter: parent.verticalCenter
                        size: root.smallGlyphSize
                        source: "media-playlist-shuffle"
                    }

                    StatusLabel {
                        objectName: "statusBarShuffleLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        text: I18n.i18nc("@info:status", "Shuffle")
                    }
                }
            }

            // Keep cancellation in reach when there is room only for the glyph.
            ToolButton {
                id: stopAfterCurrent
                objectName: "statusBarStopAfterCurrent"
                visible: root.showTrackSections && root.uiBridge.stopAfterCurrent === true
                x: modesRow.x + leadingGroups.beforeStop
                anchors.verticalCenter: parent.verticalCenter
                readonly property int fullWidth: stopGlyph.implicitWidth + root.itemGap + Math.ceil(stopLabel.implicitWidth)
                implicitWidth: leadingGroups.width >= leadingGroups.beforeStop + fullWidth
                    ? fullWidth : stopGlyph.implicitWidth
                implicitHeight: root.barHeight - 2
                padding: 0
                leftInset: -root.itemGap
                rightInset: -root.itemGap
                flat: true
                focusPolicy: Qt.TabFocus
                Accessible.name: I18n.i18nc("@action:button", "Cancel Stop After Current Track")
                onClicked: root.uiBridge.setStopAfterCurrent(false)
                Keys.onShortcutOverride: function(event) {
                    event.accepted = KeyUtils.isPlainSpace(event)
                }
                StatusToolTip {
                    owner: stopAfterCurrent
                    message: stopAfterCurrent.Accessible.name
                    visible: stopAfterCurrent.visible && (stopAfterCurrent.hovered || stopAfterCurrent.visualFocus)
                }
                background: Rectangle {
                    radius: 3
                    color: stopAfterCurrent.down ? root.uiPalette.pressed
                        : stopAfterCurrent.hovered ? root.uiPalette.hover : "transparent"
                    border.width: stopAfterCurrent.visualFocus ? 2 : 0
                    border.color: root.uiPalette.focusRing
                }
                contentItem: Row {
                    spacing: root.itemGap
                    StatusGlyph {
                        id: stopGlyph
                        anchors.verticalCenter: parent.verticalCenter
                        size: root.smallGlyphSize
                        source: "media-playback-stop"
                    }
                    StatusLabel {
                        id: stopLabel
                        anchors.verticalCenter: parent.verticalCenter
                        visible: stopAfterCurrent.width >= stopAfterCurrent.fullWidth
                        text: I18n.i18nc("@info:status", "Stop After Current Track")
                    }
                }
            }
        }

        // Edit Tags' load, until the editor shows: "Loading tags…". It opens
        // once the tags have loaded, at the size of what they hold, so a
        // slow load (many files, a network share, a disk spinning up) left
        // nothing in view for seconds after the choice. Still, as the scan
        // is.
        StatusLabel {
            id: tagLoadLabel
            objectName: "statusBarTagLoad"
            visible: root.tagLoadPending
            Layout.alignment: Qt.AlignVCenter
            Layout.minimumWidth: Math.ceil(implicitWidth)
            text: I18n.i18nc("@info:status", "Loading tags…")
            readonly property string toolTipText: I18n.i18nc("@info:tooltip",
                "Edit Tags opens once the tags have loaded")
            Accessible.role: Accessible.StaticText
            Accessible.name: tagLoadLabel.text
            Accessible.description: tagLoadLabel.toolTipText

            HoverHandler {
                id: tagLoadHover
            }
            StatusToolTip {
                objectName: "statusBarTagLoadToolTip"
                owner: tagLoadLabel
                message: tagLoadLabel.toolTipText
                visible: tagLoadHover.hovered
            }
        }

        // The library scan: "Scanning “Music”…", a bar that moves with the
        // scan's batches, and "34%"; narrow: "Scanning… 34%". Its words say
        // what the bar is (a bare bar read as a twin of the
        // Last.fm slot's). Without a total: "Scanning “Music”… 412 files",
        // the count being the progress; the bar shows once there is a total
        // to fill it against. The parts are one unit, 6 px apart, as a glyph
        // and its words are (the percent, right-aligned in the room of
        // "100%" after the words, stood some 16 px off them). The percent
        // keeps the width of "99%" after it, and "100%" once the scan is
        // done, and the count without a total that of the widest count of
        // its digits, at least "999 files", in tabular figures, so nothing in
        // the status bar moves as it counts but at the scan's last step to
        // 100% and at 1,000 and 10,000 files (the count's own width moved the
        // words left at 10, 100 and 1,000 files; the room of "100%" for the
        // whole scan left a digit's hole before the next group, which then
        // stood half again the bar's group gap off it).
        // Nothing in it moves on its own (#373: no indeterminate
        // animation), so it is still with the desktop's animations off.
        Row {
            id: scanGroup
            objectName: "statusBarScan"
            visible: root.scanning && root.showTrackSections && !root.scanGivesWayToTagLoad
            spacing: root.itemGap
            Layout.alignment: Qt.AlignVCenter
            readonly property real fraction: root.scanTotalKnown
                ? Math.min(1, root.scanProcessed / root.scanTotal)
                : 0
            Accessible.role: Accessible.StaticText
            Accessible.name: scanToolTipText.text

            StatusLabel {
                objectName: "statusBarScanLabel"
                anchors.verticalCenter: parent.verticalCenter
                text: root.narrow
                    ? I18n.i18nc("@info:status library scan in progress", "Scanning…")
                    : root.scanFolderName.length > 0
                        ? I18n.i18nc("@info:status %1 is a library folder", "Scanning “%1”…",
                            root.scanFolderName)
                        : I18n.i18nc("@info:status", "Scanning library…")
            }

            Rectangle {
                id: scanBar
                objectName: "statusBarScanBar"
                anchors.verticalCenter: parent.verticalCenter
                visible: !root.narrow && root.scanTotalKnown
                // 72 by 6 px at the default font, and larger with a larger
                // one, as the Last.fm bar is: as long as the glyphs grow,
                // and as thick as that bar grows with its glyph. Its frame
                // is the Last.fm trough's, and the fill inside it 4 px.
                readonly property int frame: scrobbleIndicator.troughFrame
                width: root.uiPalette.scaledSize(72)
                height: Math.max(4, Math.round(root.uiPalette.scaledSize(root.smallGlyphSize) / 5))
                    + 2 * frame
                radius: height / 2
                // The status bar's progress trough and fill, the Last.fm
                // bar's: a frame at 3:1 on the status bar around the view,
                // and in it the fill, the secondary text, never louder than
                // the words beside it, so that the share scanned reads
                // against the rest (a solid trough midway between the fill
                // and the status bar was 2.7:1 / 2.5:1 to each, and in a
                // light theme it washed out into the status bar).
                color: root.uiPalette.statusBarTrough
                border.width: frame
                border.color: root.uiPalette.statusBarTroughFrame

                Rectangle {
                    objectName: "statusBarScanBarFill"
                    x: scanBar.frame
                    y: scanBar.frame
                    height: scanBar.height - 2 * scanBar.frame
                    // Whole pixels of the inside, rounded down: the bar
                    // moves with the batches, and is full only once the
                    // scan is.
                    width: Math.floor((scanBar.width - 2 * scanBar.frame) * scanGroup.fraction)
                    radius: height / 2
                    color: root.uiPalette.statusBarFill
                }
            }

            StatusLabel {
                id: scanCount
                objectName: "statusBarScanCount"
                anchors.verticalCenter: parent.verticalCenter
                visible: text.length > 0
                text: root.scanCountText
                // The count keeps the room of the widest after it, the
                // bar and the words before it staying where they are: a
                // percent that of "99%" until it is 100, the files scanned
                // that of the widest count of their digits, from "999
                // files".
                width: Math.max(Math.ceil(implicitWidth), Math.ceil(widestCountMetrics.advanceWidth))
                horizontalAlignment: Text.AlignLeft

                TextMetrics {
                    id: widestCountMetrics
                    font: scanCount.font
                    text: root.scanTotalKnown
                        ? root.percentText(root.scanPercent >= 100 ? 100 : 99)
                        : root.scannedFilesText(root.scanCountReserve)
                }
            }

            HoverHandler {
                id: scanHover
            }
            StatusToolTip {
                objectName: "statusBarScanToolTip"
                owner: scanGroup
                message: scanToolTipText.text
                visible: scanHover.hovered
            }

            QtObject {
                id: scanToolTipText
                readonly property string text: {
                    const files = root.scanTotalKnown
                        ? I18n.i18ncp("@info:tooltip %2 and %3 are file counts",
                            "%2 of %3 file", "%2 of %3 files", root.scanTotal,
                            root.formatCount(root.scanProcessed), root.formatCount(root.scanTotal))
                        : root.scanProcessed > 0
                            ? I18n.i18ncp("@info:tooltip %2 is the files scanned so far",
                                "%2 file so far", "%2 files so far", root.scanProcessed,
                                root.formatCount(root.scanProcessed))
                            : ""
                    const folder = root.scanFolderName.length > 0
                        ? I18n.i18nc("@info:tooltip %1 is a library folder", "Scanning “%1”",
                            root.scanFolderName)
                        : I18n.i18nc("@info:tooltip", "Scanning the library")
                    return files.length > 0
                        ? I18n.i18nc("@info:tooltip scan, then its files", "%1: %2", folder, files)
                        : folder
                }
            }
        }

        Components.ScrobbleIndicator {
            id: scrobbleIndicator
            uiBridge: root.uiBridge
            uiPalette: root.uiPalette
            // Hidden with the other track sections while the engine is
            // stopped or not running.
            engineRunning: root.showTrackSections
            // The issues button's height, so its glyph is centred on the
            // status bar.
            blockHeight: root.barHeight - 2
            roomToBarTop: root.contentItem.y + y
            toolTipClearance: root.toolTipClearance
            Layout.alignment: Qt.AlignVCenter
            onSettingsRequested: root.lastFmSettingsRequested()
        }

        // The issues: "2 new issues" in the text colour beside a 16 px
        // glyph on a quiet plate until the user has seen them, then
        // "3 issues" in the secondary colour. A small chevron after the
        // words in both says the button opens them. The glyph is the shape
        // of the most severe new issue: an error's ring with a cross in the
        // negative colour, or for warnings alone the warning's triangle in
        // the text colour, never amber or red (every new issue was red, so
        // a scan's notice raised the alarm of a stopped engine; in the
        // secondary colour, a named warning such as "File ends early" read
        // as passive status beside "Playing"). Once all are seen there is
        // no severity glyph and no plate: a grey ring with a cross beside a
        // count read as "dismiss these", so a severity glyph here always
        // means new; the chevron only says where the button opens.
        // It opens Recent Issues; with none there is nothing to show.
        ToolButton {
            id: issuesButton
            objectName: "statusBarErrorsButton"
            visible: root.errorCount > 0
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: leftPadding + issuesRow.implicitWidth + rightPadding
            implicitHeight: root.barHeight - 2
            padding: 0
            // Its words a group gap after the group before them, its hover
            // and focus ring the bar's item gap outside them, 6 px at the
            // default font and more with a larger one, as the gaps inside
            // the other groups grow (6 px of padding on top of the gap
            // stood it half again the bar's group gap off the scan's count;
            // a fixed 6 px at 24 pt pressed the plate's edges against the
            // words). On the right, that gap as padding, which with the
            // status bar's own 6 px ends its words 12 px from the window's
            // edge at the default font, as its text starts 12 px from the
            // left one.
            leftPadding: 0
            leftInset: -root.itemGap
            rightPadding: root.itemGap
            flat: true
            focusPolicy: Qt.TabFocus
            // "1 new issue", "3 issues".
            readonly property string countText: root.hasUnseenError
                ? I18n.i18ncp("@action:button", "%1 new issue", "%1 new issues", root.unseenErrorCount)
                : I18n.i18ncp("@action:button", "%1 issue", "%1 issues", root.errorCount)
            readonly property string endsEarlyText: I18n.i18nc(
                "@action:button the one new issue: the playing file ends before its stated length",
                "File ends early")
            // Where it ends, in the transport's clock format, as the seek
            // bar's mark at the cut shows it: "File ends at 0:33" (the name
            // alone left the time to the mark, far off in the transport).
            readonly property string endsAtText: root.endsEarlySeconds < 0 ? ""
                : I18n.i18nc("@action:button the one new issue: the playing file ends before its stated "
                    + "length; %1 is the time it ends at, such as 0:33", "File ends at %1",
                    FormatUtils.formatClockTime(root.endsEarlySeconds))
            // The issue by name where it is the playing file's early end and
            // the name fits, with the time where that fits, in the room the
            // bar has with every other group as wide as it wants, the format
            // whole among them, so that the name never costs the format a
            // part. Measured from the other groups, not from this button's
            // width, which follows from it.
            readonly property real roomForName: {
                let others = 0
                let shown = 2
                for (let i = 0; i < statusRow.children.length; ++i) {
                    const item = statusRow.children[i]
                    if (!item.visible || item === issuesButton || item === leadingGroups) {
                        continue
                    }
                    others += Math.ceil(item.implicitWidth)
                    ++shown
                }
                return statusRow.width - others - leadingGroups.Layout.preferredWidth
                    - (shown - 1) * statusRow.spacing - issuesButton.leftPadding - issuesButton.rightPadding
                    - issuesGlyph.implicitWidth - issuesChevron.width - 2 * issuesRow.spacing
            }
            // The name as the label lays it out: its advance, or as far as
            // its last glyph reaches past it (by the advance alone, a name
            // 0.3 px wider as laid out fitted, and cost the format a part).
            function nameFits(name) {
                if (name.length === 0 || !issuesLabelMetrics.font) {
                    return false
                }
                const ink = issuesLabelMetrics.boundingRect(name)
                const width = Math.max(issuesLabelMetrics.advanceWidth(name), ink.x + ink.width)
                return Math.ceil(width) <= issuesButton.roomForName
            }
            readonly property bool namesEndsAt: root.currentFileEndsEarlyAlone
                && issuesButton.nameFits(issuesButton.endsAtText)
            readonly property bool namesEndsEarly: root.currentFileEndsEarlyAlone
                && (issuesButton.namesEndsAt || issuesButton.nameFits(issuesButton.endsEarlyText))
            // The issue's whole name, with its time where known, whether
            // the bar has the room for it or not: what the tooltip adds and
            // accessibility hears.
            readonly property string endsEarlyName: issuesButton.endsAtText.length > 0
                ? issuesButton.endsAtText : issuesButton.endsEarlyText
            text: issuesButton.namesEndsAt ? issuesButton.endsAtText
                : issuesButton.namesEndsEarly ? issuesButton.endsEarlyText
                : issuesButton.countText
            // The most severe new issue's glyph, from the one source the seek
            // bar's ends-early mark and Recent Issues take theirs from; a
            // warning's in the text colour, as the words beside it, so the
            // pair reads as one new issue to open.
            readonly property int glyph: root.unseenIncludesError
                ? ErrorUtils.GlyphError
                : ErrorUtils.GlyphWarning
            readonly property color glyphColor: ErrorUtils.glyphColor(issuesButton.glyph, root.uiPalette)
            // New issues stand on a quiet plate at rest, a button's shape,
            // so they read as something to open rather than as status like
            // "Playing" beside them; no banner, and no warning colour.
            readonly property bool plated: root.hasUnseenError
            // The plate: the least whole percent of the text colour, from
            // 6 %, that steps 1.19:1 off the status bar, the step 6 % makes
            // on Breeze Dark (#2d3033 on #202326). 6 % / 10 % in Breeze: at
            // 6 % a light plate stood 1.12:1 off the bar (#e3e4e5 on
            // #eff0f1) and all but vanished. Under the hover tint in both.
            readonly property color plateColor: {
                const bar = root.uiPalette.chrome
                for (let percent = 6; percent < 20; ++percent) {
                    const tint = ColorUtils.withAlpha(root.uiPalette.text, percent / 100)
                    if (ColorUtils.contrastRatio(ColorUtils.drawnOver(tint, bar), bar) >= 1.19) {
                        return tint
                    }
                }
                return ColorUtils.withAlpha(root.uiPalette.text, 0.2)
            }
            readonly property color labelColor: root.hasUnseenError
                ? root.uiPalette.text
                : root.uiPalette.textSecondary
            Accessible.name: I18n.i18nc("@action:button %1 is the issue count", "%1: show recent issues",
                issuesButton.namesEndsEarly ? issuesButton.endsEarlyName : issuesButton.text)
            // The status bar's only word on an issue it has not shown yet,
            // after the count where the button names the issue instead.
            Accessible.description: !root.hasUnseenError ? ""
                : issuesButton.namesEndsEarly
                    ? I18n.i18nc("@info accessible description: %1 is the issue count, such as "
                        + "\"1 new issue\"; %2 describes the issue", "%1. %2",
                        issuesButton.countText, ErrorUtils.describe(root.errorController.latest))
                    : ErrorUtils.describe(root.errorController.latest)
            // Keyboard focus shows the same tooltip as hover. Where the bar
            // names the early end without its time, the time first, as
            // accessibility hears it.
            StatusToolTip {
                objectName: "statusBarErrorsToolTip"
                owner: issuesButton
                message: issuesButton.namesEndsEarly && issuesButton.text !== issuesButton.endsEarlyName
                    ? issuesButton.endsEarlyName + "\n" + I18n.i18nc("@info:tooltip", "Show Recent Issues")
                    : I18n.i18nc("@info:tooltip", "Show Recent Issues")
                visible: (issuesButton.hovered || issuesButton.visualFocus) && !root.issuesOpen
            }
            onClicked: root.errorController.historyRequested()
            // Plain Space presses the focused button, not the window's
            // Play/Pause shortcut.
            Keys.onShortcutOverride: function(event) {
                event.accepted = KeyUtils.isPlainSpace(event)
            }

            background: Rectangle {
                objectName: "statusBarErrorsBackground"
                radius: 3
                // The pressed tint while pressed, a text-10% one while the
                // issues are open, and the hover tint under the pointer.
                // At rest, new issues' plate, under the hover's tint, in a
                // 1 px frame of the seam colour; seen ones have none.
                color: issuesButton.down ? root.uiPalette.pressed
                    : root.issuesOpen ? ColorUtils.withAlpha(root.uiPalette.text, 0.10)
                    : issuesButton.hovered ? root.uiPalette.hover
                    : issuesButton.plated ? issuesButton.plateColor
                    : "transparent"
                border.width: issuesButton.visualFocus ? 2 : (issuesButton.plated ? 1 : 0)
                border.color: issuesButton.visualFocus ? root.uiPalette.focusRing : root.uiPalette.seam

                Behavior on color {
                    enabled: Kirigami.Units.shortDuration > 0
                    ColorAnimation {
                        duration: Kirigami.Units.shortDuration
                        easing.type: Easing.OutCubic
                    }
                }
            }

            contentItem: Item {
                implicitWidth: issuesRow.implicitWidth
                implicitHeight: issuesRow.implicitHeight

                Row {
                    id: issuesRow
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: root.itemGap

                    StatusGlyph {
                        id: issuesGlyph
                        objectName: "statusBarErrorsGlyph"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: root.hasUnseenError
                        size: root.errorGlyphSize
                        source: Qt.resolvedUrl("../assets/" + ErrorUtils.glyphAsset(issuesButton.glyph))
                        color: issuesButton.glyphColor
                    }

                    StatusLabel {
                        id: issuesLabel
                        objectName: "statusBarErrorsLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        text: issuesButton.text
                        color: issuesButton.labelColor
                        Accessible.ignored: true
                    }

                    // A small chevron after the words, pointing up to where
                    // Recent Issues opens, in the secondary colour, new
                    // issues or seen, so the button reads as one that opens
                    // them from the first issue on (on new issues it came
                    // only once they were seen, and the first, most
                    // important state read as a badge); seen, the count
                    // still reads as a button, not as passive status like
                    // the scan's count beside it. 8 by 5 px with a 1 px
                    // stroke at the default font, growing with it.
                    Shape {
                        id: issuesChevron
                        objectName: "statusBarErrorsChevron"
                        anchors.verticalCenter: parent.verticalCenter
                        width: root.uiPalette.scaledSize(8)
                        height: root.uiPalette.scaledSize(5)
                        preferredRendererType: Shape.CurveRenderer
                        antialiasing: true
                        Accessible.ignored: true
                        readonly property real stroke: Math.max(1, Math.round(root.uiPalette.fontScale))
                        readonly property color color: root.uiPalette.textSecondary

                        ShapePath {
                            strokeColor: issuesChevron.color
                            strokeWidth: issuesChevron.stroke
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            joinStyle: ShapePath.RoundJoin
                            startX: issuesChevron.stroke / 2
                            startY: issuesChevron.height - issuesChevron.stroke / 2
                            PathLine { x: issuesChevron.width / 2; y: issuesChevron.stroke / 2 }
                            PathLine {
                                x: issuesChevron.width - issuesChevron.stroke / 2
                                y: issuesChevron.height - issuesChevron.stroke / 2
                            }
                        }
                    }
                }

                FontMetrics {
                    id: issuesLabelMetrics
                    font: issuesLabel.font
                }
            }
        }
    }
}
