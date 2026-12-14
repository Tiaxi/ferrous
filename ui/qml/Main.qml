// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import QtQml 2.15
import Qt.labs.platform 1.1 as Platform
import FerrousUi 1.0
import org.kde.kirigami 2.20 as Kirigami
import "components" as Components
import "controllers" as Controllers
import "dialogs" as Dialogs
import "logic/ErrorUtils.js" as ErrorUtils
import "logic/FormatUtils.js" as FormatUtils
import "logic/PathUtils.js" as PathUtils
import "logic/PlainText.js" as PlainText
import "panes" as Panes
import "viewers" as Viewers

ApplicationWindow {
    id: root
    width: windowLayoutController.initialWidth
    height: windowLayoutController.initialHeight
    minimumWidth: root.contentMinimumWidth
    minimumHeight: root.contentMinimumHeight
    // Shown by windowLayoutController once the saved layout is applied.
    visible: false
    readonly property string appDisplayName: "Ferrous"
    // A viewer has no title strip in the main window, so the window's title
    // names it: "Morning Tide Field — Ferrous Visualization".
    readonly property string visualizationViewerName: I18n.i18nc(
        "@title:window the visualization viewer; %1 is the application name", "%1 Visualization",
        root.appDisplayName)
    readonly property string albumArtViewerName: I18n.i18nc(
        "@title:window the album art viewer; %1 is the application name", "%1 Album Art",
        root.appDisplayName)
    // A preview from Replace from iTunes names what it shows:
    // "iTunes Artwork — Ferrous Album Art".
    readonly property string albumArtViewerTitleName: viewerController.albumArtPreviewActive
            && viewerController.comparisonLabel.length > 0
        ? I18n.i18nc("@title:window %1 is what the album art viewer shows; %2 is the viewer's name",
                     "%1 \u2014 %2", viewerController.comparisonLabel, root.albumArtViewerName)
        : root.albumArtViewerName
    function titleFor(name) {
        const context = playbackController.windowTitleContext()
        return context.length > 0
            ? I18n.i18nc("@title:window now playing, application name", "%1 \u2014 %2", context, name)
            : name
    }
    title: root.titleFor(root.useWholeScreenViewerMode
        ? root.appDisplayName
        : (viewerController.spectrogramViewerOpen
            ? root.visualizationViewerName
            : (viewerController.albumArtViewerOpen ? root.albumArtViewerTitleName : root.appDisplayName)))
    readonly property int albumArtViewerDecodeWidth: Math.max(
        1024,
        Math.ceil(Math.max(
            root.width,
            albumArtViewerShell.popupWidth,
            albumArtViewerShell.wholeScreenWidth)))
    readonly property int albumArtViewerDecodeHeight: Math.max(
        1024,
        Math.ceil(Math.max(
            root.height,
            albumArtViewerShell.popupHeight,
            albumArtViewerShell.wholeScreenHeight)))
    property string pendingFolderDialogContext: ""
    property string pendingFileDialogContext: ""
    property string pendingLibraryRootDialogMode: ""
    property string pendingLibraryRootPath: ""
    property string pendingLibraryRootName: ""
    // The backend stopped without being asked to, so no control works anymore.
    readonly property bool backendStopped: (root.uiBridge.backendFailure || "").length > 0
    // Where Playback's actions can act, which its menu's items and the
    // transport's buttons show as Breeze's disabled state; the actions stay
    // on for the shortcuts. Play and Pause need a track, Stop one that plays
    // or is paused, and Previous and Next a queue, as MPRIS has CanGoPrevious
    // and CanGoNext.
    readonly property bool playPauseCanAct: root.uiBridge.queueLength > 0
        || root.uiBridge.playbackState !== "Stopped"
    readonly property bool stopCanAct: root.uiBridge.playbackState !== "Stopped"
    readonly property bool skipCanAct: root.uiBridge.queueLength > 0
    readonly property real snappyScrollFlickDeceleration: 18000
    readonly property real snappyScrollMaxFlickVelocity: 1400
    // Whether the window is on screen: visible, not minimized, and exposed.
    readonly property bool visualFeedsEnabled: windowPresence.shown
    readonly property bool useWholeScreenViewerMode: uiBridge.viewerFullscreenMode === 1
    readonly property var uiBridge: (typeof bridge !== "undefined" && bridge)
        ? bridge
        : bridgeFallback
    readonly property var tagEditorApi: (typeof tagEditor !== "undefined" && tagEditor)

        ? tagEditor
        : tagEditorFallback
    readonly property var propertiesApi: (typeof itemProperties !== "undefined" && itemProperties)
        ? itemProperties
        : propertiesFallback
    readonly property var displaySleepInhibitorApi:
        (typeof displaySleepInhibitor !== "undefined" && displaySleepInhibitor)
        ? displaySleepInhibitor
        : null
    readonly property var globalSearchModelApi: (uiBridge
        && uiBridge.globalSearchModel
        && uiBridge.globalSearchModel.nextSelectableIndex)
        ? uiBridge.globalSearchModel
        : globalSearchModelFallback
    readonly property var libraryTreeModel: (typeof libraryModel !== "undefined" && libraryModel)
        ? libraryModel
        : null
    readonly property var spectrogramFftChoices: [512, 1024, 2048, 4096, 8192]
    readonly property var uiPalette: uiPaletteObject
    readonly property var overlayHost: Overlay.overlay
    readonly property bool themeIsDark: uiPalette.themeIsDark
    readonly property color uiPaneColor: uiPalette.uiPaneColor
    readonly property color uiSurfaceColor: uiPalette.uiSurfaceColor
    readonly property color uiSurfaceAltColor: uiPalette.uiSurfaceAltColor
    readonly property color uiSurfaceRaisedColor: uiPalette.uiSurfaceRaisedColor
    readonly property color uiHeaderColor: uiPalette.uiHeaderColor
    readonly property color uiSectionColor: uiPalette.uiSectionColor
    readonly property color uiColumnsColor: uiPalette.uiColumnsColor
    readonly property color uiBorderColor: uiPalette.uiBorderColor
    readonly property color uiTextColor: uiPalette.uiTextColor
    readonly property color uiMutedTextColor: uiPalette.uiMutedTextColor
    readonly property color uiSelectionColor: uiPalette.uiSelectionColor
    readonly property color uiSelectionTextColor: uiPalette.uiSelectionTextColor
    readonly property color uiActiveIndicatorColor: uiPalette.uiActiveIndicatorColor

    WindowPresence {
        id: windowPresence
        window: root
    }

    Components.UiPalette {
        id: uiPaletteObject
        windowRoot: root
    }

    Controllers.GlobalSearchController {
        id: globalSearchController
        objectName: "globalSearchController"
        uiBridge: root.uiBridge
        globalSearchModelApi: root.globalSearchModelApi
        requestLibraryRevealForSearchRow: libraryController.requestRevealForSearchRow
        focusLibraryViewForNavigation: libraryController.focusViewForNavigation
        requestOpenInFileBrowserForSearchRow: libraryController.requestOpenInFileBrowserForSearchRow
        openProperties: root.openProperties
    }

    Controllers.QueueController {
        id: queueController
        objectName: "queueController"
        uiBridge: root.uiBridge
        autoCenterSelection: windowLayoutController.initialFollowCurrentTrack
        tagEditorApi: root.tagEditorApi
        openTagEditorDialog: function() { tagEditorDialog.open() }
        openProperties: root.openProperties
        playAt: function(index) { playbackController.playAt(index) }
        openFindInQueue: function() { findInQueueAction.trigger() }
    }

    Controllers.PlaybackController {
        id: playbackController
        objectName: "playbackController"
        uiBridge: root.uiBridge
        visualFeedsEnabled: root.visualFeedsEnabled
        positionStepSeconds: transportBar.positionStepSeconds
        frameRate: windowPresence.screenRefreshRate
    }

    Controllers.LibraryController {
        id: libraryController
        objectName: "libraryController"
        uiBridge: root.uiBridge
        libraryModel: root.libraryTreeModel
        tryCaptureGlobalSearchPrefill: globalSearchController.tryCapturePrefill
        tagEditorApi: root.tagEditorApi
        openTagEditorDialog: function() { tagEditorDialog.open() }
        openProperties: root.openProperties
    }

    Controllers.ErrorController {
        id: errorController
        objectName: "errorController"
        onHistoryRequested: recentErrorsDialog.open()
    }

    Controllers.ViewerController {
        id: viewerController
        objectName: "viewerController"
        uiBridge: root.uiBridge
        useWholeScreenViewerMode: root.useWholeScreenViewerMode
        visualizationMode: windowLayoutController.initialVisualizationMode
    }

    Controllers.WindowLayoutController {
        id: windowLayoutController
        objectName: "windowLayoutController"
        uiBridge: root.uiBridge
        window: root
        viewerController: viewerController
        queueController: queueController
    }

    // The visualization's least height: two stereo lanes of about 100 px,
    // and eight of 24 px. At 24 pt in the least window, 1000 by 720 px, it
    // leaves the queue its header and five whole rows by default (at 220 px
    // the queue missed the fifth by a pixel and kept four, the plot taking
    // a row's room over its minimum).
    readonly property int visualizationMinimumHeight: 200
    // The narrowest window the design is drawn for: at a large font, the
    // panes give up columns rather than make the window's minimum wider.
    readonly property int narrowWindowWidth: 1000
    // The split handles are the seams between the panes, 1 px thick.
    readonly property int splitHandleAllowance: 1
    // The smallest window that shows every pane at its own minimum size,
    // with the level meter whether it is shown or not, so that the window's
    // minimum does not change with a setting.
    readonly property int contentMinimumWidth: Math.ceil(Math.max(
        sidebarPane.SplitView.minimumWidth + rightSplit.SplitView.minimumWidth
            + root.splitHandleAllowance,
        transportBar.implicitWidth))
    readonly property int contentMinimumHeight: Math.ceil(
        (root.menuBar && root.menuBar.visible ? root.menuBar.implicitHeight : 0)
        + transportBar.implicitHeight
        + queuePane.SplitView.minimumHeight
        + root.visualizationMinimumHeight
        + root.splitHandleAllowance + transportSeam.height
        + (root.footer ? root.footer.implicitHeight : 0))

    readonly property var libraryViewRef: libraryController.view

    // A fullscreen viewer is a modal window over the main one, so the recent
    // errors open in its window. Anything else is drawn in the main window,
    // above the viewer popups.
    readonly property var recentErrorsHost: {
        if (root.useWholeScreenViewerMode && viewerController.spectrogramViewerOpen
                && spectrogramViewerShell.windowHost) {
            return spectrogramViewerShell.windowHost
        }
        if (root.useWholeScreenViewerMode && viewerController.albumArtViewerOpen
                && albumArtViewerShell.windowHost) {
            return albumArtViewerShell.windowHost
        }
        return root.overlayHost
    }

    function canOpenTagEditorForLibrary(rowMap) {
        return libraryController.canOpenTagEditorForRow(rowMap)
    }

    function openItunesArtworkDialog() {
        viewerController.openItunesArtworkDialog(itunesArtworkDialog)
    }

    QtObject {
        id: globalSearchModelFallback
        function rowDataAt(index) { return ({}) }
        function isSelectableIndex(index) { return false }
        function nextSelectableIndex(startIndex, step, wrap) { return -1 }
    }

    QtObject {
        id: bridgeFallback
        property string playbackState: "Stopped"
        property var playbackClock: null
        property string durationText: "00:00"
        property real durationSeconds: 0
        property real volume: 1.0
        property int queueLength: 0
        property bool savingPlaylist: false
        property string queueDurationText: "0:00"
        property var queueRows: []
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playingQueueLengthText: ""
        property string currentTrackPath: ""
        property real currentPlaySerial: 0
        property string currentTrackCoverPath: ""
        // The tracks the text and the cover are of, as BridgeClient tells them.
        property string currentTrackTextPath: ""
        property string currentTrackCoverTrackPath: ""
        property string currentTrackTitle: ""
        property string currentTrackArtist: ""
        property string currentTrackAlbum: ""
        property string currentTrackGenre: ""
        property var currentTrackYear: null
        property int currentTrackNumber: 0
        property int currentTrackTotal: 0
        property var currentTrackTreeKeys: []
        property string currentTrackLibraryPath: ""
        property string currentTrackFormatLabel: ""
        property string currentTrackChannelLayoutText: ""
        property string currentTrackChannelLayoutIconKey: ""
        property int currentTrackChannels: 0
        property var currentTrackChannelLabels: []
        property bool moggLayoutAvailable: false
        property bool automaticMoggLayout: false
        function setAutomaticMoggLayout(automatic) {}
        property int currentTrackSampleRateHz: 0
        property int currentTrackBitDepth: 0
        property int currentTrackCurrentBitrateKbps: 0
        property var waveformPeaksPacked: ""
        property real waveformCoverageSeconds: 0
        property bool waveformComplete: false
        property bool waveformEndsEarly: false
        property var mutedChannels: []
        property int panChannels: 0
        property var channelPans: []
        function setChannelPan(channel, pan) {}
        function resetChannelPans() {}
        property var channelLevels: []
        function setChannelLevel(channel, attenuation) {}
        function resetChannelLevels() {}
        property real dbRange: 132
        property int fftSize: 8192
        property int spectrogramViewMode: 0
        property int spectrogramDisplayMode: 0
        property int viewerFullscreenMode: 0
        property bool preventDisplaySleepInFullscreen: true
        property bool showFullscreenTitleStrip: false
        property bool stretchShortTracks: true
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property int repeatMode: 0
        property bool shuffleEnabled: false
        property bool stopAfterCurrent: false
        property bool showFps: false
        property bool showLevelMeter: false
        property bool showSpectrogramCrosshair: false
        property bool showSpectrogramScale: false
        property bool showFrequencyLegend: true
        property bool spectrogramZoomEnabled: true
        property var soloedChannels: []
        property double mutedChannelsMask: 0
        property int channelButtonsVisibility: 1
        property bool systemMediaControlsEnabled: true
        property bool libraryWatchEnabled: true
        property bool includeVideos: false
        property var audioTracks: []
        property int audioTrack: 0
        function selectAudioTrack(number) { audioTrack = number }
        function setIncludeVideos(value) { includeVideos = value }
        property var queueColumnWidths: ({})
        property var keyboardShortcuts: ({})
        property bool lastFmScrobblingEnabled: false
        property bool lastFmBuildConfigured: false
        property string lastFmUsername: ""
        property int lastFmAuthState: 0
        property int lastFmPendingScrobbleCount: 0
        property int lastFmDroppedScrobbleCount: 0
        property string lastFmStatusText: ""
        property bool lastFmShowScrobbleProgress: true
        property bool lastFmNowPlayingShortTracks: true
        property bool lastFmSendScrobblesAtPlayEnd: false
        property string audioOutputId: ""
        property string audioOutputName: ""
        property bool pauseOnOutputDisconnect: true
        property var audioDevices: []
        property int replayGainMode: 0
        property double replayGainPreampDb: 0
        property double replayGainUntaggedDb: 0
        property bool showReplayGainInStatusBar: true
        property int replayGainSource: 0
        property double replayGainSourceDb: 0
        property double replayGainAppliedPreampDb: 0
        property double replayGainAppliedDb: 0
        property bool replayGainPeakLimited: false
        property int replayGainAuto: 0
        property bool lastFmScrobblingPaused: false
        property int lastFmScrobbleState: 0
        property int lastFmScrobbleIneligibility: 0
        property int lastFmScrobbleListenedMs: 0
        property int lastFmScrobbleThresholdMs: 0
        property string lastFmScrobbleMessage: ""
        property int sampleRateHz: 48000
        property var libraryAlbums: []
        property var libraryTreeBinary: ""
        property int libraryVersion: 0
        property bool libraryScanInProgress: false
        property bool libraryLoaded: true
        property int libraryRootCount: 0
        property int libraryTrackCount: 0
        property int libraryArtistCount: 0
        property int libraryAlbumCount: 0
        property var libraryExpandedKeys: []
        property bool libraryViewStateAvailable: false
        property string libraryViewSelectionKey: ""
        property string libraryViewAnchorKey: ""
        property real libraryViewAnchorOffset: 0
        property var libraryRoots: []
        property var libraryRootEntries: []
        property int librarySortMode: 0
        property string fileBrowserName: I18n.i18nc("@label generic application name", "File Manager")
        property int libraryScanRootsCompleted: 0
        property int libraryScanRootsTotal: 0
        property int libraryScanDiscovered: 0
        property int libraryScanProcessed: 0
        property int libraryScanTotal: -1
        property real libraryScanFilesPerSecond: 0
        property real libraryScanEtaSeconds: -1
        property var globalSearchArtistResults: []
        property var globalSearchAlbumResults: []
        property var globalSearchTrackResults: []
        property int globalSearchArtistCount: 0
        property int globalSearchAlbumCount: 0
        property int globalSearchTrackCount: 0
        property int globalSearchSeq: 0
        // No results: the search's functions come from
        // globalSearchModelFallback, and the results view, which took that
        // object for a model of one row, has none.
        property var globalSearchModel: null
        // The query the results answer, which tests set: nothing was
        // found for it where there are no rows.
        property string globalSearchResultsQuery: ""
        property var itunesArtworkResults: []
        property var itunesArtworkTarget: ({})
        property bool itunesArtworkLoading: false
        property string itunesArtworkStatusText: ""
        property bool itunesArtworkFailed: false
        property string itunesArtworkErrorText: ""
        property string diagnosticsText: ""
        property string diagnosticsLogPath: ""
        property bool diagnosticsLoading: false
        property bool diagnosticsShown: false
        property bool connected: false
        property string backendFailure: ""
        // What saveStateBeforeQuit fails with, as BridgeClient's
        // quitSaveFailureMap gives it; null for a save that succeeds.
        property var stateSaveFailure: null
        // Leaves saveStateBeforeQuit unanswered, so tests can answer it
        // with stateSaveFinished in the order they choose.
        property bool holdStateSaveAnswers: false
        property int lastStateSaveRequestId: 0
        signal playbackChanged()
        signal trackIdentityChanged()
        signal trackMetadataChanged()
        signal snapshotChanged()
        signal libraryChanged()
        signal libraryScanChanged()
        signal analysisChanged()
        signal libraryTreeFrameReceived(int version, var treeBytes)
        signal libraryRevealRequested(var expandKeys, string selectionKey)
        signal globalSearchResultsChanged()
        signal itunesArtworkChanged()
        signal imageFileDetailsChanged(string path)
        signal diagnosticsChanged()
        signal diagnosticsLinesAdded(string lines, int droppedLines)
        signal bridgeError(string message, int category, int severity, string subject, string detail,
            bool failedToPlay)
        signal precomputedSpectrogramChunkReady(var data, int bins, int channelCount, int columns,
            int startIndex, int totalEstimate, int sampleRate, int hopSize,
            real coverage, bool complete, bool bufferReset, bool clearHistory, var trackToken, var generation)
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        function play() {}
        function pause() {}
        function stop() {}
        function next() {}
        function previous() {}
        // Where the latest seek went, for tests; -1 before any.
        property bool scrubbing: false
        property real scrubStart: -1
        property real scrubRate: 0
        function beginScrub(seconds, rate) {
            scrubStart = seconds
            scrubRate = rate
            scrubbing = true
            return true
        }
        function setScrubRate(rate) { scrubRate = rate }
        function endScrub() { scrubbing = false }
        property real lastSeekSeconds: -1
        function seek(seconds) { lastSeekSeconds = seconds }
        function setVolume(value) { volume = value }
        function setFftSize(value) { fftSize = value }
        function setSpectrogramViewMode(value) { spectrogramViewMode = value }
        function setSpectrogramDisplayMode(value) { spectrogramDisplayMode = value }
        function setViewerFullscreenMode(value) { viewerFullscreenMode = value }
        function setPreventDisplaySleepInFullscreen(value) { preventDisplaySleepInFullscreen = value }
        function setShowFullscreenTitleStrip(value) { showFullscreenTitleStrip = value }
        function setStretchShortTracks(value) { stretchShortTracks = value }
        function setDbRange(value) { dbRange = Math.max(50, Math.min(150, value)) }
        function setLogScale(value) { logScale = value }
        function setSpectrogramFrequencyCap(value) { spectrogramFrequencyCap = value }
        function setRepeatMode(mode) { repeatMode = mode }
        function setShuffleEnabled(value) { shuffleEnabled = value }
        function setStopAfterCurrent(value) { stopAfterCurrent = value }
        function setShowFps(value) { showFps = value }
        function setShowLevelMeter(value) { showLevelMeter = value }
        // As BridgeClient::settingDefaults, which the bridge's tests check.
        function settingDefaults() {
            return {
                fftSize: 8192, spectrogramViewMode: 0, spectrogramDisplayMode: 0,
                viewerFullscreenMode: 0, dbRange: 132, logScale: false, showFps: false,
                showLevelMeter: false, librarySortMode: 0, systemMediaControlsEnabled: true,
                preventDisplaySleepInFullscreen: true, showFullscreenTitleStrip: false,
                stretchShortTracks: true, showSpectrogramCrosshair: false,
                showSpectrogramScale: false, showFrequencyLegend: true, channelButtonsVisibility: 1,
                spectrogramZoomEnabled: true, libraryWatchEnabled: true, includeVideos: false,
                spectrogramFrequencyCap: false, lastFmShowScrobbleProgress: true,
                lastFmNowPlayingShortTracks: true, lastFmSendScrobblesAtPlayEnd: false,
                audioOutputId: "", pauseOnOutputDisconnect: true,
                lastFmScrobblingEnabled: false, replayGainMode: 0, replayGainPreampDb: 0,
                replayGainUntaggedDb: 0, showReplayGainInStatusBar: true
            }
        }
        function setShowSpectrogramCrosshair(value) { showSpectrogramCrosshair = value }
        function setShowFrequencyLegend(value) { showFrequencyLegend = value }
        function setShowSpectrogramScale(value) { showSpectrogramScale = value }
        function setSpectrogramZoomEnabled(value) { spectrogramZoomEnabled = value }
        property int spectralPlotTag: 0
        function setSpectralPlot(tag) { spectralPlotTag = tag }
        function setSpectrogramZoomLevel(level) {}
        function setSpectrogramWidgetWidth(width) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSystemMediaControlsEnabled(value) { systemMediaControlsEnabled = value }
        function setLibraryWatchEnabled(value) { libraryWatchEnabled = value }
        function setLastFmScrobblingEnabled(value) { lastFmScrobblingEnabled = value }
        function beginLastFmAuth() {}
        function completeLastFmAuth() {}
        function disconnectLastFm() {}
        function setLastFmScrobblingPaused(value) { lastFmScrobblingPaused = value }
        function setLastFmShowScrobbleProgress(value) { lastFmShowScrobbleProgress = value }
        function setLastFmNowPlayingShortTracks(value) { lastFmNowPlayingShortTracks = value }
        function setLastFmSendScrobblesAtPlayEnd(value) { lastFmSendScrobblesAtPlayEnd = value }
        function setAudioOutput(id, name, pause) {
            audioOutputId = id
            audioOutputName = name
            pauseOnOutputDisconnect = pause
        }
        function setReplayGainMode(value) { replayGainMode = value }
        function setReplayGainPreampDb(value) { replayGainPreampDb = value }
        function setReplayGainUntaggedDb(value) { replayGainUntaggedDb = value }
        function setShowReplayGainInStatusBar(value) { showReplayGainInStatusBar = value }
        function playAt(index) {}
        function selectQueueIndex(index) { selectedQueueIndex = index }
        // Find in Queue: the results model tests set, and the queries.
        property var queueSearchModel: null
        property bool queueSearchBusy: false
        property string queueSearchResultsQuery: ""
        property var queueSearchQueries: []
        function setQueueSearchQuery(query) { queueSearchQueries = queueSearchQueries.concat([query]) }
        function jumpToQueueRow(index) { queueCommands = queueCommands.concat(["jump to " + index]) }
        // The queue edits asked for, for tests.
        property var queueCommands: []
        function removeAt(index) { queueCommands = queueCommands.concat(["remove " + index]) }
        function removeIndices(indices) {
            queueCommands = queueCommands.concat(["remove " + indices.join(",")])
        }
        function moveQueue(from, to) {}
        function clearQueue() { queueCommands = queueCommands.concat(["clear"]) }
        // The rows marked to play next, by row, with their places; see
        // BridgeClient.
        property var playNextPlaces: ({})
        readonly property int playNextCount: Object.keys(playNextPlaces).length
        function playNextPlace(row) { return playNextPlaces[row] || 0 }
        function allPlayNext(rows) {
            return rows.length > 0 && rows.every(function(row) { return (playNextPlaces[row] || 0) > 0 })
        }
        function togglePlayNext(rows) {
            queueCommands = queueCommands.concat(["play next " + rows.join(",")])
        }
        function clearPlayNext() { queueCommands = queueCommands.concat(["clear play next"]) }
        // The queue change the user can undo; see BridgeClient.
        property double queueUndoId: 0
        property int queueUndoKind: 0
        property int queueUndoTrackCount: 0
        signal queueUndoRestored(var rows)
        function undoQueueChange() { queueCommands = queueCommands.concat(["undo " + queueUndoId]) }
        property double queueRedoId: 0
        property int queueRedoKind: 0
        function redoQueueChange() { queueCommands = queueCommands.concat(["redo " + queueRedoId]) }
        function replaceAlbumAt(index) {}
        function appendAlbumAt(index) {}
        function playTrack(path) {}
        function appendTrack(path) {}
        function replaceAlbumByKey(artist, album) {}
        function appendAlbumByKey(artist, album) {}
        function replaceArtistByName(artist) {}
        function appendArtistByName(artist) {}
        function replaceAllLibraryTracks() {}
        function appendAllLibraryTracks() {}
        function replaceWithPaths(paths) {}
        function appendPaths(paths) {}
        function saveQueueAsPlaylist(destination) {}
        function insertPaths(paths, row) {}
        function playLibraryItems(items) {}
        function appendLibraryItems(items) {}
        // The library's Play Next calls, for tests.
        property int playedNextLibraryItems: 0
        function playNextLibraryItems(items) { playedNextLibraryItems += 1 }
        function playNextTrack(path) {}
        function playNextAlbumByKey(artist, album) {}
        function playNextArtistByName(artist) {}
        function insertLibraryItems(items, row) {}
        function moveQueueRows(rows, before) {}
        function shiftQueueRows(rows, direction) {}
        function libraryAlbumCoverAt(index) { return "" }
        function libraryThumbnailSource(path) { return "" }
        function queueTrackNumberAt(index) { return null }
        // As BridgeClient::queuePathAt, over the rows tests set: a list of
        // rows, or a QueueRowsModel.
        function queuePathAt(index) {
            const rows = queueRows
            if (rows && typeof rows.rowCount === "function") {
                return index >= 0 && index < rows.rowCount()
                    ? (rows.data(rows.index(index, 0), Qt.UserRole + 7) || "")
                    : ""
            }
            const row = rows && typeof rows.length === "number" ? rows[index] : null
            return row && row.path ? row.path : ""
        }
        // As BridgeClient::queueContainsPath: a QueueRowsModel answers from
        // its index of paths.
        function queueContainsPath(path) {
            const rows = queueRows
            return rows && typeof rows.containsPath === "function"
                ? rows.containsPath(path)
                : queueIndexOfPath(path) >= 0
        }
        // As BridgeClient::queueIndexOfPath, over the rows tests set: a list
        // of rows, or a QueueRowsModel, whose PathRole is Qt.UserRole + 7.
        function queueIndexOfPath(path) {
            const rows = queueRows
            if (rows && typeof rows.rowCount === "function") {
                for (let i = 0; i < rows.rowCount(); ++i) {
                    if (rows.data(rows.index(i, 0), Qt.UserRole + 7) === path) {
                        return i
                    }
                }
                return -1
            }
            for (let i = 0; i < (rows || []).length; ++i) {
                if ((rows[i] || {}).path === path) {
                    return i
                }
            }
            return -1
        }
        function addLibraryRoot(path, name) {}
        function setLibraryRootName(path, name) {}
        function removeLibraryRoot(path) {}
        function rescanLibraryRoot(path) {}
        function rescanAllLibraryRoots() {}
        function setLibraryNodeExpanded(key, expanded) {}
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
        // The tracks shown in the library, for tests.
        property var shownInLibrary: []
        function showTrackInLibrary(path) { shownInLibrary = shownInLibrary.concat([path]) }
        function setLibrarySortMode(mode) { librarySortMode = mode }
        function setGlobalSearchQuery(query) {}
        function searchCurrentTrackArtworkSuggestions() {}
        function clearItunesArtworkSuggestions() {}
        function itunesArtworkResultAt(index) { return ({}) }
        function prepareItunesArtworkSuggestion(index) {}
        function applyItunesArtworkSuggestion(index) {}
        function openInFileBrowser(path) {}
        function openContainingFolder(path) {}
        function requestImageFileDetails(path) {}
        function cachedImageFileDetails(path) { return ({}) }
        function imageFileDetails(path) { return ({}) }
        function scanRoot(path) {}
        function scanDefaultMusicRoot() {}
        function requestSnapshot() {}
        function hasSavedWindowLayout() { return true }
        function savedWindowLayout() { return ({}) }
        function setWindowLayout(layout) {}
        function setQueueColumnWidth(column, width) {
            const widths = Object.assign({}, bridgeFallback.queueColumnWidths)
            if (width > 0) {
                widths[column] = width
            } else {
                delete widths[column]
            }
            bridgeFallback.queueColumnWidths = widths
        }
        function setKeyboardShortcuts(shortcuts) {
            bridgeFallback.keyboardShortcuts = Object.assign({}, shortcuts)
            return true
        }
        function shutdown() {}
        signal stateSaveFinished(int requestId, bool saved, var failure)
        function saveStateBeforeQuit() {
            const requestId = ++bridgeFallback.lastStateSaveRequestId
            const failure = bridgeFallback.stateSaveFailure
            if (!bridgeFallback.holdStateSaveAnswers) {
                Qt.callLater(function() {
                    bridgeFallback.stateSaveFinished(requestId, !failure, failure || ({}))
                })
            }
            return requestId
        }
        function clearDiagnostics() {}
        function reloadDiagnosticsFromDisk() {}
        function flushDiagnostics() {}
        // Counts the copies, for tests; there is no log here.
        property int diagnosticsCopiesWithoutPaths: 0
        function copyDiagnosticsWithoutPaths() {
            bridgeFallback.diagnosticsCopiesWithoutPaths += 1
        }
        // BridgeClient also logs it; there is no log here.
        function reportUiError(category, severity, subject, message) {
            bridgeFallback.bridgeError(message, category, severity, subject, "", false)
        }
        function toggleChannelMute(channelIndex) {}
        function soloChannel(channelIndex) {}
        function isChannelSilent(channelIndex) { return false }
        function setChannelButtonsVisibility(value) { channelButtonsVisibility = value }
    }

    QtObject {
        id: propertiesFallback
        property bool loading: false
        property string kind: ""
        property string subject: ""
        property string title: ""
        property int itemCount: 0
        property var details: ({})
        property string errorText: ""
        property var queueRows: []
        function load(request) { return false }
        function close() {}
    }

    // Opens Properties for `request`, a PropertiesController request.
    function openProperties(request) {
        if (root.propertiesApi.load(request)) {
            propertiesDialog.open()
        }
    }

    QtObject {
        id: tagEditorFallback
        property bool open: false
        property bool loading: false
        property bool saving: false
        property bool dirty: false
        property string statusText: ""
        property string statusDetails: ""
        property var statusDetailSections: []
        property bool statusIsError: false
        property int selectedCount: 0
        property var operationFiles: []
        property ListModel tableModel: ListModel {}
        signal statusChanged()
        signal renamePreviewReady(var rows, string error)
        function openSelection(selections) { return false }
        function openForPaths(paths) { return false }
        function close() {}
        function reload() {}
        function save() { return false }
        function renameSelectedFiles() { return false }
        function previewRenameSelectedFiles() { return false }
        function renamePreviewedFiles() { return false }
        function setSelectedRows(rows) {}
        function selectedRows() { return [] }
        function selectRange(first, last) {}
        function toggleRowSelected(row) {}
        function selectAllRows() {}
        function loadedPaths() { return [] }
        function leadingRows(limit) { return [] }
        function bulkValue(field) { return "" }
        function bulkValueMixed(field) { return false }
        function extraValuesNote(field) { return "" }
        function bulkFieldChanged(field) { return false }
        function bulkOriginalValue(field) { return "" }
        function bulkOriginalValueMixed(field) { return false }
        function revertBulkField(field) {}
        function fieldChanged(field) { return false }
        function revertField(field) {}
        function applyBulkField(field, value) {}
        function applyBulkFieldToRows(rows, field, value) {}
        function setCell(row, field, value) {}
        function applyEnglishTitleCase(field) {}
        function applyFinnishCapitalize(field) {}
        function applyGenreCapitalize() {}
        function autoNumber(startingTrack, startingDisc, writeDiscNumbers, writeTotals, resetOnFolder, resetOnDiscChange) {}
    }

    // The queue's state column, for the state glyph and the place to play
    // next side by side: 34 px at the default font, and never less than its
    // two insets, the error mark's lane and a digit of the place at its
    // size (PlayNextMark's font): 71 px at 24 pt, where 68 px shrank the
    // place to 71 % of the row's number. A longer place reaches into the
    // glyph's lane on a row without a glyph.
    readonly property int playlistIndicatorColumnWidth: Math.max(Math.round(uiPalette.rowHeight * 34 / 26),
        2 * Math.round(4 * uiPalette.rowHeight / 26) + uiPalette.scaledSize(16)
        + Math.ceil(playNextDigitMetrics.advanceWidth))
    // The queue's number column: what the two columns had before the state
    // column held both marks, less the state column (20 px at the default
    // font, 37 px at 24 pt), or as the widest number, of no fewer than
    // three digits. They had 54 px: the number's 26 px, as wide as a row is
    // tall and most of it empty before its right-aligned digits, and the
    // state column's 28 px, where a marked playing row crowded its play
    // mark against the seam. Three digits, so the column, and the title
    // column after it, stay put as a queue of a hundred tracks or more
    // fills an empty one (sized for two, they moved 3 px on the first Play
    // of a large album); a thousand tracks widen it by a digit.
    readonly property int playlistOrderColumnWidth: Math.ceil(Math.max(
        uiPalette.rowHeight + Math.round(uiPalette.rowHeight * 28 / 26) - playlistIndicatorColumnWidth,
        playlistOrderTextMetrics.advanceWidth))

    TextMetrics {
        id: playNextDigitMetrics
        font.family: uiPalette.baseFont.family
        font.pointSize: uiPalette.smallPointSize
        font.weight: Font.DemiBold
        font.features: uiPalette.tabularFigures
        text: "8"
    }

    TextMetrics {
        id: playlistOrderTextMetrics
        font.family: uiPalette.baseFont.family
        font.pointSize: uiPalette.basePointSize
        font.features: uiPalette.tabularFigures
        text: FormatUtils.playlistOrderText(Math.max(998, uiBridge.queueLength - 1))
    }

    function openDiagnostics() {
        diagnosticsDialog.open()
    }

    // Selects the queue's row of `path` and brings it into view, with the
    // keyboard on the queue.
    function showQueuePath(path) {
        return root.showQueueRow(root.uiBridge.queueIndexOfPath ? root.uiBridge.queueIndexOfPath(path) : -1)
    }

    // Selects queue row `index` and brings it into view, with the keyboard
    // on the queue.
    function showQueueRow(index) {
        if (index < 0) {
            return false
        }
        queueController.setSingleSelection(index)
        queueController.ensureIndexVisible(index)
        if (queueController.view) {
            queueController.view.forceActiveFocus(Qt.OtherFocusReason)
        }
        return true
    }

    function submitExternalImport(paths, replaceQueue) {
        if (!paths || paths.length === 0) {
            return false
        }
        if (replaceQueue) {
            uiBridge.replaceWithPaths(paths)
        } else {
            uiBridge.appendPaths(paths)
        }
        return true
    }

    function openExternalFiles() {
        pendingFileDialogContext = "open"
        externalFileDialog.open()
    }

    function addExternalFiles() {
        pendingFileDialogContext = "append"
        externalFileDialog.open()
    }

    function addExternalFolder() {
        pendingFolderDialogContext = "append-external-folder"
        scanFolderDialog.open()
    }

    // A folder chosen in the folder dialog: added to the queue, or, named
    // first, to the library.
    function takeChosenFolder(localPath) {
        const context = pendingFolderDialogContext
        pendingFolderDialogContext = ""
        if (localPath.length === 0) {
            return
        }
        if (context === "append-external-folder") {
            root.submitExternalImport([localPath], false)
        } else {
            root.openLibraryRootNameDialog("add", localPath, "")
        }
    }

    function promptAddLibraryRoot(contextValue) {
        pendingFolderDialogContext = contextValue || ""
        scanFolderDialog.open()
    }

    function openLibraryRootNameDialog(modeValue, pathValue, nameValue) {
        pendingLibraryRootDialogMode = modeValue || ""
        pendingLibraryRootPath = pathValue || ""
        pendingLibraryRootName = nameValue || ""
        libraryRootNameDialog.open()
    }

    function resetLibraryRootNameDialog() {
        pendingLibraryRootDialogMode = ""
        pendingLibraryRootPath = ""
        pendingLibraryRootName = ""
    }

    // The window's actions. Menus show them; their shortcuts work wherever
    // the main window has focus. Titles are Title Case, and an item that
    // opens a dialog ends in "…". Each menu bar action's shortcuts can be
    // changed: its shortcutId names them in the settings, and must not
    // change; shortcutActionGroups lists them.
    readonly property var keyboardShortcutOverrides: root.uiBridge.keyboardShortcuts || ({})

    // File
    Components.ShortcutAction {
        id: openFilesAction
        objectName: "openFilesAction"
        shortcutId: "open_files"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Open Files…")
        icon.name: "document-open"
        standardKey: StandardKey.Open
        enabled: !root.viewerOpen
        onTriggered: root.openExternalFiles()
    }
    Components.ShortcutAction {
        id: addFilesAction
        objectName: "addFilesAction"
        shortcutId: "add_files"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Add Files to Queue…")
        icon.name: "media-playlist-append"
        onTriggered: root.addExternalFiles()
    }
    // The folder dialog picks one folder.
    Components.ShortcutAction {
        id: addFolderAction
        objectName: "addFolderAction"
        shortcutId: "add_folder"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Add &Folder to Queue…")
        icon.name: "folder-add"
        onTriggered: root.addExternalFolder()
    }
    Components.ShortcutAction {
        id: saveQueueAsPlaylistAction
        objectName: "saveQueueAsPlaylistAction"
        shortcutId: "save_queue_as_playlist"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Save Queue as Playlist…")
        icon.name: "document-save-as"
        defaultKeyBindings: ["Ctrl+Shift+S"]
        enabled: uiBridge.queueLength > 0 && !root.viewerOpen && !uiBridge.savingPlaylist
            && !savePlaylistDialog.visible && root.quitStateRequestId === 0
        onTriggered: savePlaylistDialog.open()
    }
    // As Configure Ferrous › Library adds one.
    Components.ShortcutAction {
        id: addLibraryFolderAction
        objectName: "addLibraryFolderAction"
        shortcutId: "add_library_folder"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Add Library Fol&der…")
        // The symbolic one, a note at every size: from 32 px "folder-music"
        // is the places' coloured folder, a solid block under the shortcuts
        // list's mask at 24 pt.
        icon.name: "folder-music-symbolic"
        onTriggered: root.promptAddLibraryRoot("add-library-root")
    }
    Components.ShortcutAction {
        id: playAllLibraryTracksAction
        objectName: "playAllLibraryTracksAction"
        shortcutId: "play_whole_library"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Play Whole Library")
        icon.name: "media-playback-start"
        enabled: libraryController.canPlayAllTracks()
        onTriggered: libraryController.playAllTracks()
    }
    Components.ShortcutAction {
        id: appendAllLibraryTracksAction
        objectName: "appendAllLibraryTracksAction"
        shortcutId: "queue_whole_library"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Add &Whole Library to Queue")
        icon.name: "media-playlist-append"
        enabled: libraryController.canPlayAllTracks()
        onTriggered: libraryController.appendAllTracks()
    }
    Components.ShortcutAction {
        id: quitAction
        objectName: "quitAction"
        shortcutId: "quit"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Quit")
        icon.name: "application-exit"
        standardKey: StandardKey.Quit
        // Closing the window, not quitting, runs onClosing, which saves the
        // settings and the queue and stops the backend.
        onTriggered: root.close()
    }

    // Edit
    Components.ShortcutAction {
        id: undoQueueChangeAction
        objectName: "undoQueueChangeAction"
        shortcutId: "undo"
        overrides: root.keyboardShortcutOverrides
        text: {
            switch (uiBridge.queueUndoKind) {
            case 1:
                return I18n.i18nc("@action:inmenu", "&Undo Clear Queue")
            case 2:
                return I18n.i18nc("@action:inmenu", "&Undo Remove from Queue")
            case 3:
                return I18n.i18nc("@action:inmenu", "&Undo Replace Queue")
            case 4:
                return I18n.i18nc("@action:inmenu", "&Undo Move in Queue")
            case 5:
                return I18n.i18nc("@action:inmenu", "&Undo Add to Queue")
            case 6:
                return I18n.i18nc("@action:inmenu", "&Undo Play Next")
            default:
                return I18n.i18nc("@action:inmenu", "&Undo")
            }
        }
        shortcutText: I18n.i18nc("@action keyboard shortcut of Edit › Undo", "Undo")
        icon.name: "edit-undo"
        // Text fields keep Ctrl+Z for their own text.
        standardKey: StandardKey.Undo
        enabled: uiBridge.queueUndoId > 0 && !root.viewerOpen
        onTriggered: uiBridge.undoQueueChange()
    }
    Components.ShortcutAction {
        id: redoQueueChangeAction
        objectName: "redoQueueChangeAction"
        shortcutId: "redo"
        overrides: root.keyboardShortcutOverrides
        text: {
            switch (uiBridge.queueRedoKind) {
            case 1:
                return I18n.i18nc("@action:inmenu", "&Redo Clear Queue")
            case 2:
                return I18n.i18nc("@action:inmenu", "&Redo Remove from Queue")
            case 3:
                return I18n.i18nc("@action:inmenu", "&Redo Replace Queue")
            case 4:
                return I18n.i18nc("@action:inmenu", "&Redo Move in Queue")
            case 5:
                return I18n.i18nc("@action:inmenu", "&Redo Add to Queue")
            case 6:
                return I18n.i18nc("@action:inmenu", "&Redo Play Next")
            default:
                return I18n.i18nc("@action:inmenu", "&Redo")
            }
        }
        shortcutText: I18n.i18nc("@action keyboard shortcut of Edit › Redo", "Redo")
        icon.name: "edit-redo"
        // Text fields keep Ctrl+Shift+Z for their own text.
        standardKey: StandardKey.Redo
        enabled: uiBridge.queueRedoId > 0 && !root.viewerOpen
        onTriggered: uiBridge.redoQueueChange()
    }
    // Opens search, named for what it searches beside Find in Queue, and
    // with the same glyph, so the two read as a pair; Breeze has no find
    // glyph of its own for a queue or a library. Text fields keep Ctrl+F;
    // the search field takes it to edit its query.
    Components.ShortcutAction {
        id: globalSearchAction
        objectName: "findAction"
        shortcutId: "find"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Find in Library…")
        icon.name: "edit-find"
        standardKey: StandardKey.Find
        enabled: !root.viewerOpen
        onTriggered: globalSearchController.openDialog()
    }
    // Opens Find in Queue, which finds tracks in the queue alone and plays
    // them without replacing it. Ctrl+J, as Winamp's Jump to File was J.
    Components.ShortcutAction {
        id: findInQueueAction
        objectName: "findInQueueAction"
        shortcutId: "find_in_queue"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Find in &Queue…")
        icon.name: "edit-find"
        defaultKeyBindings: ["Ctrl+J"]
        enabled: uiBridge.queueLength > 0 && !root.viewerOpen
        onTriggered: queueSearchDialog.openPalette()
    }
    // The one menu item that clears the queue; Undo brings it back.
    Components.ShortcutAction {
        id: clearQueueAction
        objectName: "clearQueueAction"
        shortcutId: "clear_queue"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Clear Queue")
        // Breeze's broom, a line glyph as Undo's, Redo's and Find's beside
        // it, not edit-clear-list's filled badge, the one solid shape in
        // the menu.
        icon.name: "edit-clear-all"
        enabled: uiBridge.queueLength > 0 && !root.viewerOpen
        onTriggered: uiBridge.clearQueue()
    }
    // Unmarks every queue row marked to play next; the rows stay. The
    // queue's Q and its context menu mark and unmark rows.
    Components.ShortcutAction {
        id: clearPlayNextAction
        objectName: "clearPlayNextAction"
        shortcutId: "clear_play_next"
        overrides: root.keyboardShortcutOverrides
        // The feature's name, as the queue's Remove from Play Next has it:
        // "Marks" was a word no other place used.
        text: I18n.i18nc("@action:inmenu", "Clear Play &Next")
        // Breeze's line glyph for "none", as the queue's Remove from Play
        // Next has: it unmarks every row as that does a few. Not edit-clear's
        // filled badge, the one solid shape in the menu, nor a second
        // broom beside Clear Queue's (edit-clear-history is the same
        // drawing), which would make the two Clear items look alike.
        icon.name: "dialog-cancel"
        enabled: uiBridge.playNextCount > 0 && !root.viewerOpen
        onTriggered: uiBridge.clearPlayNext()
    }
    // Queue edits with no menu item of their own in the menu bar: the
    // queue's context menu offers them for its rows.
    Components.ShortcutAction {
        id: moveTrackUpAction
        objectName: "moveTrackUpAction"
        shortcutId: "move_track_up"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Move Up")
        defaultKeyBindings: ["Ctrl+Shift+Up"]
        enabled: !root.viewerOpen
        onTriggered: queueController.moveSelected(-1)
    }
    Components.ShortcutAction {
        id: moveTrackDownAction
        objectName: "moveTrackDownAction"
        shortcutId: "move_track_down"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Move Down")
        defaultKeyBindings: ["Ctrl+Shift+Down"]
        enabled: !root.viewerOpen
        onTriggered: queueController.moveSelected(1)
    }
    Components.ShortcutAction {
        id: selectPreviousTrackAction
        objectName: "selectPreviousTrackAction"
        shortcutId: "select_previous_track"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Select Previous Track")
        defaultKeyBindings: ["Ctrl+Up"]
        enabled: uiBridge.queueLength > 0 && !root.viewerOpen
        onTriggered: queueController.selectRelative(-1)
    }
    Components.ShortcutAction {
        id: selectNextTrackAction
        objectName: "selectNextTrackAction"
        shortcutId: "select_next_track"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Select Next Track")
        defaultKeyBindings: ["Ctrl+Down"]
        enabled: uiBridge.queueLength > 0 && !root.viewerOpen
        onTriggered: queueController.selectRelative(1)
    }

    // View
    Components.ShortcutAction {
        id: visualizationViewerAction
        objectName: "visualizationViewerAction"
        shortcutId: "visualization_viewer"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Open &Visualization Viewer")
        icon.name: "view-media-visualization"
        defaultKeyBindings: ["F11"]
        // Also closes it: the viewer repeats the shortcut.
        onTriggered: viewerController.toggleSpectrogramViewer()
    }
    Components.ShortcutAction {
        id: albumArtViewerAction
        objectName: "albumArtViewerAction"
        shortcutId: "album_art_viewer"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Open &Album Art Viewer")
        icon.name: "view-preview"
        defaultKeyBindings: ["Shift+F11"]
        enabled: viewerController.albumArtViewerOpen
            || (uiBridge.currentTrackCoverPath || "").length > 0
        onTriggered: viewerController.toggleAlbumArtViewer()
    }
    // The plot's two modes, as its mode switch offers them.
    ActionGroup {
        id: visualizationModeGroup
        exclusive: true
    }
    Components.ShortcutAction {
        id: spectrogramModeAction
        objectName: "spectrogramModeAction"
        shortcutId: "spectrogram_mode"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu visualization mode", "&Spectrogram")
        defaultKeyBindings: ["Ctrl+1"]
        checkable: true
        checked: viewerController.shownMode === 0
        ActionGroup.group: visualizationModeGroup
        onTriggered: viewerController.setVisualizationMode(0)
    }
    Components.ShortcutAction {
        id: waveformModeAction
        objectName: "waveformModeAction"
        shortcutId: "waveform_mode"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu visualization mode", "&Waveform")
        defaultKeyBindings: ["Ctrl+2"]
        checkable: true
        checked: viewerController.shownMode === 1
        ActionGroup.group: visualizationModeGroup
        onTriggered: viewerController.setVisualizationMode(1)
    }
    Components.ShortcutAction {
        id: spectralPanModeAction
        objectName: "spectralPanModeAction"
        shortcutId: "spectral_pan_mode"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu visualization mode", "Spectral &Pan")
        defaultKeyBindings: ["Ctrl+3"]
        enabled: viewerController.pairAvailable
        checkable: true
        checked: viewerController.shownMode === 2
        ActionGroup.group: visualizationModeGroup
        onTriggered: viewerController.setVisualizationMode(2)
    }
    Components.ShortcutAction {
        id: spectralPhaseModeAction
        objectName: "spectralPhaseModeAction"
        shortcutId: "spectral_phase_mode"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu visualization mode", "Spectral P&hase")
        defaultKeyBindings: ["Ctrl+4"]
        enabled: viewerController.pairAvailable
        checkable: true
        checked: viewerController.shownMode === 3
        ActionGroup.group: visualizationModeGroup
        onTriggered: viewerController.setVisualizationMode(3)
    }
    Components.ShortcutAction {
        id: showLevelMeterAction
        objectName: "showLevelMeterAction"
        shortcutId: "show_level_meter"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Show &Level Meter")
        checkable: true
        checked: uiBridge.showLevelMeter
        onTriggered: uiBridge.setShowLevelMeter(checked)
    }
    Components.ShortcutAction {
        id: showScaleAction
        objectName: "showScaleAction"
        shortcutId: "show_scale"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Show Axis Labels and &Time Scale")
        checkable: true
        checked: uiBridge.showSpectrogramScale
        enabled: viewerController.shownMode !== 1
        onTriggered: uiBridge.setShowSpectrogramScale(checked)
    }
    Components.ShortcutAction {
        id: showFrequencyLegendAction
        objectName: "showFrequencyLegendAction"
        shortcutId: "show_frequency_legend"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Show Frequency Le&gend")
        checkable: true
        checked: uiBridge.showFrequencyLegend
        enabled: viewerController.shownMode >= 2
        onTriggered: uiBridge.setShowFrequencyLegend(checked)
    }
    Components.ShortcutAction {
        id: autoCenterSelectionAction
        objectName: "followCurrentTrackAction"
        shortcutId: "follow_current_track"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Follow Current Track in Queue")
        checkable: true
        checked: queueController.autoCenterSelection
        onTriggered: queueController.autoCenterSelection = checked
    }
    // The seams between the panes, held where they are against a stray
    // drag. "Panes", as Ferrous calls them: Dolphin's "Lock Panels" is for
    // panels that dock, and these are a split's. No default key; one can
    // be set in Configure Keyboard Shortcuts.
    Components.ShortcutAction {
        id: lockPanesAction
        objectName: "lockPanesAction"
        shortcutId: "lock_panes"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Loc&k Panes")
        checkable: true
        checked: windowLayoutController.panesLocked
        onTriggered: windowLayoutController.setPanesLocked(checked)
    }
    // Restore both plots' default zooms, as the viewer's Reset does.
    // Ctrl+0 is KDE's Actual Size key. The album art viewer zooms the art,
    // not the plot, so it leaves the key alone.
    Components.ShortcutAction {
        id: resetZoomAction
        objectName: "resetZoomAction"
        shortcutId: "reset_zoom"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Reset Zoom")
        icon.name: "zoom-original"
        defaultKeyBindings: ["Ctrl+0"]
        enabled: visualizationSurface.zoomed && !viewerController.albumArtViewerOpen
        onTriggered: visualizationSurface.resetZoom()
    }
    // The shown plot back to following the playhead, at once, playing or
    // paused, after a middle-drag has panned it away. A focused library
    // keeps F for its type-ahead; the album art viewer leaves it alone, as
    // it does Reset Zoom's key. Breeze's go-jump, a stroke reaching a
    // point, as the view goes back to the playhead's place: a line glyph,
    // as Reset Zoom's beside it (without one, the plot's pair read as one
    // command and a stray).
    Components.ShortcutAction {
        id: followPlayheadAction
        objectName: "followPlayheadAction"
        shortcutId: "follow_playhead"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Follow &Playhead")
        icon.name: "go-jump"
        defaultKeyBindings: ["F"]
        enabled: visualizationSurface.detached && !viewerController.albumArtViewerOpen
        onTriggered: visualizationSurface.followPlayhead()
    }

    // Playback
    Components.ShortcutAction {
        id: playPauseAction
        objectName: "playPauseAction"
        shortcutId: "play_pause"
        overrides: root.keyboardShortcutOverrides
        // What it does now: Pause while playing, Play otherwise.
        text: playbackController.isPlaying
            ? I18n.i18nc("@action:inmenu", "&Pause")
            : I18n.i18nc("@action:inmenu", "&Play")
        shortcutText: I18n.i18nc("@action keyboard shortcut of Playback › Play or Pause", "Play/Pause")
        icon.name: playbackController.isPlaying ? "media-playback-pause" : "media-playback-start"
        // Text fields take Space for typing before shortcuts see it.
        defaultKeyBindings: ["Space"]
        onTriggered: playbackController.togglePlayPause()
    }
    Action {
        id: playAction
        text: I18n.i18nc("@action:inmenu", "Play")
        icon.name: "media-playback-start"
        onTriggered: uiBridge.play()
    }
    Action {
        id: pauseAction
        text: I18n.i18nc("@action:inmenu", "Pause")
        icon.name: "media-playback-pause"
        onTriggered: uiBridge.pause()
    }
    Components.ShortcutAction {
        id: stopAction
        objectName: "stopAction"
        shortcutId: "stop"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Stop")
        icon.name: "media-playback-stop"
        // Not Ctrl+Space, which switches input methods in Fcitx and IBus,
        // nor Shift+Space, which toggles full-width input in Fcitx.
        defaultKeyBindings: ["Ctrl+Shift+Space"]
        onTriggered: uiBridge.stop()
    }
    Components.ShortcutAction {
        id: stopAfterCurrentAction
        objectName: "stopAfterCurrentAction"
        shortcutId: "stop_after_current"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Stop &After Current Track")
        enabled: root.stopCanAct
        checkable: true
        checked: uiBridge.stopAfterCurrent
        onTriggered: uiBridge.setStopAfterCurrent(checked)
    }
    Components.ShortcutAction {
        id: previousAction
        objectName: "previousAction"
        shortcutId: "previous"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "P&revious")
        icon.name: "media-skip-backward"
        defaultKeyBindings: ["Ctrl+Left"]
        onTriggered: uiBridge.previous()
    }
    Components.ShortcutAction {
        id: nextAction
        objectName: "nextAction"
        shortcutId: "next"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Next")
        icon.name: "media-skip-forward"
        defaultKeyBindings: ["Ctrl+Right"]
        onTriggered: uiBridge.next()
    }
    Components.ShortcutAction {
        id: seekBackwardAction
        objectName: "seekBackwardAction"
        shortcutId: "seek_backward"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Seek &Backward")
        icon.name: "media-seek-backward"
        defaultKeyBindings: ["Shift+Left"]
        enabled: playbackController.canSeek
        onTriggered: playbackController.seekBy(-root.keyboardSeekStepSeconds)
    }
    Components.ShortcutAction {
        id: seekForwardAction
        objectName: "seekForwardAction"
        shortcutId: "seek_forward"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Seek &Forward")
        icon.name: "media-seek-forward"
        defaultKeyBindings: ["Shift+Right"]
        enabled: playbackController.canSeek
        onTriggered: playbackController.seekBy(root.keyboardSeekStepSeconds)
    }
    Components.ShortcutAction {
        id: shuffleAction
        objectName: "shuffleAction"
        shortcutId: "shuffle"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "S&huffle")
        checkable: true
        checked: uiBridge.shuffleEnabled
        onTriggered: uiBridge.setShuffleEnabled(checked)
    }
    // Repeat: one of three, under the "Repeat" heading. The wording is
    // the status bar's: "Repeat One Track", "Repeat Whole Queue".
    ActionGroup {
        id: repeatModeGroup
        exclusive: true
    }
    Components.ShortcutAction {
        id: repeatOffAction
        objectName: "repeatOffAction"
        shortcutId: "repeat_off"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu repeat mode", "&Off")
        checkable: true
        checked: uiBridge.repeatMode === 0
        ActionGroup.group: repeatModeGroup
        onTriggered: uiBridge.setRepeatMode(0)
    }
    Components.ShortcutAction {
        id: repeatOneAction
        objectName: "repeatOneAction"
        shortcutId: "repeat_one"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu repeat mode", "One &Track")
        checkable: true
        checked: uiBridge.repeatMode === 1
        ActionGroup.group: repeatModeGroup
        onTriggered: uiBridge.setRepeatMode(1)
    }
    Components.ShortcutAction {
        id: repeatAllAction
        objectName: "repeatAllAction"
        shortcutId: "repeat_all"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu repeat mode", "&Whole Queue")
        checkable: true
        checked: uiBridge.repeatMode === 2
        ActionGroup.group: repeatModeGroup
        onTriggered: uiBridge.setRepeatMode(2)
    }
    Components.ShortcutAction {
        id: volumeUpAction
        objectName: "volumeUpAction"
        shortcutId: "volume_up"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Volume &Up")
        // No glyph, nor Volume Down: Breeze's loud and quiet speakers differ
        // only in how faint their waves are, which 16 px does not show, and
        // its plus and minus do not say volume. The two read as words, as
        // Mute beside them.
        defaultKeyBindings: ["Alt+Up"]
        onTriggered: playbackController.changeVolumeBy(root.keyboardVolumeStep)
    }
    Components.ShortcutAction {
        id: volumeDownAction
        objectName: "volumeDownAction"
        shortcutId: "volume_down"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Volume &Down")
        defaultKeyBindings: ["Alt+Down"]
        onTriggered: playbackController.changeVolumeBy(-root.keyboardVolumeStep)
    }
    Components.ShortcutAction {
        id: muteAction
        objectName: "muteAction"
        shortcutId: "mute"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Mute")
        // Not Ctrl+M, which KDE applications use to show the menu bar.
        defaultKeyBindings: ["Ctrl+Shift+M"]
        checkable: true
        checked: playbackController.volumeMuted
        onTriggered: playbackController.toggleMutedVolume()
    }

    // Settings
    // Ctrl+Alt+, beside Configure's Ctrl+Shift+,.
    Components.ShortcutAction {
        id: configureShortcutsAction
        objectName: "configureShortcutsAction"
        shortcutId: "configure_shortcuts"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "Configure Keyboard S&hortcuts…")
        icon.name: "configure-shortcuts"
        defaultKeyBindings: ["Ctrl+Alt+,"]
        enabled: !root.viewerOpen
        onTriggered: keyboardShortcutsDialog.open()
    }
    Components.ShortcutAction {
        id: preferencesAction
        objectName: "configureAction"
        shortcutId: "configure"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Configure Ferrous…")
        icon.name: "configure"
        standardKey: StandardKey.Preferences
        enabled: !root.viewerOpen
        onTriggered: preferencesDialog.open()
    }

    // Help
    Components.ShortcutAction {
        id: reportBugAction
        objectName: "reportBugAction"
        shortcutId: "report_bug"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Report Bug…")
        icon.name: "tools-report-bug"
        onTriggered: Qt.openUrlExternally(root.bugReportUrl)
    }
    Components.ShortcutAction {
        id: diagnosticsAction
        objectName: "diagnosticsAction"
        shortcutId: "diagnostics"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&Diagnostics…")
        icon.name: "view-list-details"
        onTriggered: root.openDiagnostics()
    }
    Components.ShortcutAction {
        id: aboutAction
        objectName: "aboutAction"
        shortcutId: "about"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "&About Ferrous")
        // The app icon's own 16 px drawing, which is built in.
        icon.source: "qrc:/icons/hicolor/16x16/apps/ferrous.svg"
        onTriggered: aboutDialog.open()
    }
    Components.ShortcutAction {
        id: aboutKdeAction
        objectName: "aboutKdeAction"
        shortcutId: "about_kde"
        overrides: root.keyboardShortcutOverrides
        text: I18n.i18nc("@action:inmenu", "About &KDE")
        icon.name: "kde"
        onTriggered: aboutKdeDialog.open()
    }

    // The artwork of the current track, from the cover's menus.
    Action {
        id: replaceFromItunesAction
        text: I18n.i18nc("@action:inmenu", "Replace from iTunes…")
        // An icon, as every other menu's items have, so the cover's menu
        // starts its text where they do.
        icon.name: "download"
        enabled: viewerController.currentTrackItunesArtworkDisabledReason().length === 0
        onTriggered: root.openItunesArtworkDialog()
    }

    // The actions whose shortcuts can be changed, by the menu they are in,
    // in its order; the queue's moves and selections, which no menu has,
    // are with the Edit menu's.
    readonly property var shortcutActionGroups: [
        {
            name: "file",
            title: I18n.i18nc("@title:group keyboard shortcuts of the File menu", "File"),
            actions: [
                openFilesAction, addFilesAction, addFolderAction, saveQueueAsPlaylistAction,
                addLibraryFolderAction, playAllLibraryTracksAction, appendAllLibraryTracksAction, quitAction
            ]
        },
        {
            name: "edit",
            title: I18n.i18nc("@title:group keyboard shortcuts of the Edit menu", "Edit"),
            actions: [
                undoQueueChangeAction, redoQueueChangeAction, globalSearchAction, findInQueueAction,
                clearQueueAction,
                clearPlayNextAction, moveTrackUpAction, moveTrackDownAction, selectPreviousTrackAction, selectNextTrackAction
            ]
        },
        {
            name: "view",
            title: I18n.i18nc("@title:group keyboard shortcuts of the View menu", "View"),
            actions: [
                visualizationViewerAction, albumArtViewerAction, spectrogramModeAction, waveformModeAction, spectralPanModeAction, spectralPhaseModeAction,
                showLevelMeterAction, showScaleAction, showFrequencyLegendAction,
                autoCenterSelectionAction, resetZoomAction,
                followPlayheadAction, lockPanesAction
            ]
        },
        {
            name: "playback",
            title: I18n.i18nc("@title:group keyboard shortcuts of the Playback menu", "Playback"),
            actions: [
                playPauseAction, stopAction, stopAfterCurrentAction, previousAction, nextAction,
                seekBackwardAction, seekForwardAction, shuffleAction, repeatOffAction, repeatOneAction, repeatAllAction,
                volumeUpAction, volumeDownAction, muteAction
            ]
        },
        {
            name: "settings",
            title: I18n.i18nc("@title:group keyboard shortcuts of the Settings menu", "Settings"),
            actions: [configureShortcutsAction, preferencesAction]
        },
        {
            name: "help",
            title: I18n.i18nc("@title:group keyboard shortcuts of the Help menu", "Help"),
            actions: [reportBugAction, diagnosticsAction, aboutAction, aboutKdeAction]
        }
    ]
    readonly property var shortcutActions: root.shortcutActionGroups.reduce(
        function(all, group) { return all.concat(group.actions) }, [])

    // The actions' keys, which they do not take themselves.
    Components.WindowShortcuts {
        actions: root.shortcutActions
    }

    readonly property string bugReportUrl: "https://github.com/Tiaxi/ferrous/issues/new"
    readonly property real keyboardSeekStepSeconds: 5
    readonly property real keyboardVolumeStep: 0.05
    readonly property bool viewerOpen: viewerController.spectrogramViewerOpen
        || viewerController.albumArtViewerOpen
    // What works in the viewers too. Viewer popups are modal, which blocks
    // the main window's shortcuts, so they repeat these.
    readonly property var viewerActions: [
        playPauseAction, stopAction, previousAction, nextAction,
        seekBackwardAction, seekForwardAction,
        volumeUpAction, volumeDownAction, muteAction,
        visualizationViewerAction, albumArtViewerAction,
        spectrogramModeAction, waveformModeAction, spectralPanModeAction, spectralPhaseModeAction, resetZoomAction, followPlayheadAction,
        quitAction
    ]
    // Whether Plasma's Global Menu takes the menus (GlobalMenu.h). Tests
    // set it, offscreen where there is none.
    property bool globalMenuAvailable: GlobalMenu.available
    // The menus as a native menu bar, which Qt exports to the Global Menu,
    // while it takes them; the window's own bar is hidden then. Made with
    // no parent: its items' shortcuts must be in no window (GlobalMenuBar).
    property var globalMenuBar: null
    onGlobalMenuAvailableChanged: root.updateGlobalMenuBar()

    function updateGlobalMenuBar() {
        if (root.globalMenuAvailable && root.globalMenuBar === null) {
            root.globalMenuBar = globalMenuBarComponent.createObject(null, {
                source: root.menuBar,
                window: root
            })
        } else if (!root.globalMenuAvailable && root.globalMenuBar !== null) {
            root.globalMenuBar.destroy()
            root.globalMenuBar = null
        }
    }

    Component {
        id: globalMenuBarComponent
        Components.GlobalMenuBar {}
    }

    Component.onDestruction: {
        if (root.globalMenuBar !== null)
            root.globalMenuBar.destroy()
    }

    // The menus take the style's size, icons and motion. The open or hovered
    // title is lit with the selection tint, as in the lists.
    menuBar: MenuBar {
        objectName: "mainMenuBar"
        visible: root.globalMenuBar === null
        delegate: Components.AppMenuBarItem {
            uiPalette: root.uiPalette
        }

        Components.AppMenu {
            objectName: "fileMenu"
            title: I18n.i18nc("@title:menu", "&File")
            Components.AppMenuItem { action: openFilesAction }
            Components.AppMenuItem { action: addFilesAction }
            Components.AppMenuItem { action: addFolderAction }
            Components.AppMenuItem { action: saveQueueAsPlaylistAction }
            MenuSeparator {}
            // A setting of the library, apart from the items that play it.
            Components.AppMenuItem { action: addLibraryFolderAction }
            MenuSeparator {}
            Components.AppMenuItem { action: playAllLibraryTracksAction }
            Components.AppMenuItem { action: appendAllLibraryTracksAction }
            // Beside the items that play the whole library, which it
            // tells about. No shortcut: it is not used often enough.
            Components.AppMenuItem {
                objectName: "libraryPropertiesMenuItem"
                text: I18n.i18nc("@action:inmenu", "Library P&roperties")
                icon.name: "document-properties"
                enabled: (root.uiBridge.libraryRootCount || 0) > 0
                onTriggered: root.openProperties({
                    subject: "library",
                    title: "",
                    items: [{ kind: "library" }]
                })
            }
            MenuSeparator {}
            Components.AppMenuItem { action: quitAction }
        }
        Components.AppMenu {
            objectName: "editMenu"
            title: I18n.i18nc("@title:menu", "&Edit")
            Components.AppMenuItem { action: undoQueueChangeAction }
            Components.AppMenuItem { action: redoQueueChangeAction }
            MenuSeparator {}
            Components.AppMenuItem { action: globalSearchAction }
            Components.AppMenuItem { action: findInQueueAction }
            MenuSeparator {}
            Components.AppMenuItem { action: clearQueueAction }
            Components.AppMenuItem { action: clearPlayNextAction }
        }
        Components.AppMenu {
            objectName: "viewMenu"
            title: I18n.i18nc("@title:menu", "&View")
            Components.AppMenuItem { action: visualizationViewerAction }
            Components.AppMenuItem { action: albumArtViewerAction }
            MenuSeparator {}
            Components.MenuHeading {
                objectName: "visualizationHeading"
                text: I18n.i18nc("@title:menu visualization modes", "Visualization")
            }
            Components.AppMenuItem {
                action: spectrogramModeAction
                Accessible.description: I18n.i18nc("@info", "Visualization")
            }
            Components.AppMenuItem {
                action: waveformModeAction
                Accessible.description: I18n.i18nc("@info", "Visualization")
            }
            Components.AppMenuItem { action: spectralPanModeAction }
            Components.AppMenuItem { action: spectralPhaseModeAction }
            MenuSeparator {}
            Components.AppMenuItem { action: showLevelMeterAction }
            Components.AppMenuItem { action: showScaleAction }
            Components.AppMenuItem { action: showFrequencyLegendAction }
            MenuSeparator {}
            // By what they act on: the plot, then the queue. Two items
            // that follow read as one another's variants in one group.
            Components.AppMenuItem { action: resetZoomAction }
            Components.AppMenuItem { action: followPlayheadAction }
            MenuSeparator {}
            // The panes' own, last: what the queue's pane scrolls to, and
            // whether the seams between the panes move. One section, not
            // two of one item each.
            Components.AppMenuItem { action: autoCenterSelectionAction }
            Components.AppMenuItem { action: lockPanesAction }
        }
        Components.AppMenu {
            id: playbackMenu
            objectName: "playbackMenu"
            readonly property Components.MoggLayoutItems moggLayouts: Components.MoggLayoutItems {
                uiBridge: root.uiBridge
                targetMenu: playbackMenu
            }
            readonly property Components.AudioTrackItems soundtracks: Components.AudioTrackItems {
                uiBridge: root.uiBridge
                targetMenu: playbackMenu
            }
            title: I18n.i18nc("@title:menu", "&Playback")
            // Off where they cannot act, here and on the transport: the
            // actions stay on for the shortcuts.
            Components.ConditionalMenuItem {
                action: playPauseAction
                canAct: root.playPauseCanAct
            }
            Components.ConditionalMenuItem {
                action: stopAction
                canAct: root.stopCanAct
            }
            Components.AppMenuItem { action: stopAfterCurrentAction }
            Components.ConditionalMenuItem {
                action: previousAction
                canAct: root.skipCanAct
            }
            Components.ConditionalMenuItem {
                action: nextAction
                canAct: root.skipCanAct
            }
            MenuSeparator {}
            Components.AppMenuItem { action: seekBackwardAction }
            Components.AppMenuItem { action: seekForwardAction }
            MenuSeparator {}
            Components.AppMenuItem { action: shuffleAction }
            // A heading starts a group, as View's Visualization does:
            // without the rule Shuffle read as the first of Repeat's.
            MenuSeparator {}
            Components.MenuHeading {
                objectName: "repeatHeading"
                text: I18n.i18nc("@title:menu repeat modes", "Repeat")
            }
            Components.AppMenuItem {
                action: repeatOffAction
                Accessible.description: I18n.i18nc("@info", "Repeat")
            }
            Components.AppMenuItem {
                action: repeatOneAction
                Accessible.description: I18n.i18nc("@info", "Repeat")
            }
            Components.AppMenuItem {
                action: repeatAllAction
                Accessible.description: I18n.i18nc("@info", "Repeat")
            }
            MenuSeparator {}
            Components.AppMenuItem { action: volumeUpAction }
            Components.AppMenuItem { action: volumeDownAction }
            Components.AppMenuItem { action: muteAction }
        }
        Components.AppMenu {
            objectName: "settingsMenu"
            title: I18n.i18nc("@title:menu", "&Settings")
            Components.AppMenuItem { action: configureShortcutsAction }
            Components.AppMenuItem { action: preferencesAction }
        }
        Components.AppMenu {
            objectName: "helpMenu"
            title: I18n.i18nc("@title:menu", "&Help")
            Components.AppMenuItem { action: reportBugAction }
            Components.AppMenuItem { action: diagnosticsAction }
            MenuSeparator {}
            Components.AppMenuItem { action: aboutAction }
            Components.AppMenuItem { action: aboutKdeAction }
        }
    }

    Dialogs.AboutKdeDialog {
        id: aboutKdeDialog
        uiPalette: root.uiPalette
        windowRoot: root
    }

    Dialogs.AboutDialog {
        id: aboutDialog
        uiPalette: root.uiPalette
        windowRoot: root
    }

    Dialogs.PreferencesDialog {
        id: preferencesDialog
        objectName: "preferencesDialog"
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        windowRoot: root
        spectrogramFftChoices: root.spectrogramFftChoices
        promptAddLibraryRoot: root.promptAddLibraryRoot
        openLibraryRootNameDialog: root.openLibraryRootNameDialog
        resetZoomShortcut: resetZoomAction.keyBindings.length > 0
            ? StandardKeys.nativeText(resetZoomAction.keyBindings[0])
            : ""
    }

    Dialogs.KeyboardShortcutsDialog {
        id: keyboardShortcutsDialog
        objectName: "keyboardShortcutsDialog"
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        windowRoot: root
        actionGroups: root.shortcutActionGroups
        viewerActions: root.viewerActions
    }

    // Over Configure Ferrous while it is open, whose Library page asks for
    // it; over the main window otherwise.
    Dialogs.LibraryRootNameDialog {
        id: libraryRootNameDialog
        objectName: "libraryRootNameDialog"
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        windowRoot: preferencesDialog.visible ? preferencesDialog : root
        dialogMode: root.pendingLibraryRootDialogMode
        pathValue: root.pendingLibraryRootPath
        nameValue: root.pendingLibraryRootName
        onDismissed: root.resetLibraryRootNameDialog()
    }

    Dialogs.GlobalSearchDialog {
        controller: globalSearchController
        uiPalette: root.uiPalette
        windowRoot: root
        anchorItem: transportBar
        snappyScrollFlickDeceleration: root.snappyScrollFlickDeceleration
        snappyScrollMaxFlickVelocity: root.snappyScrollMaxFlickVelocity
    }

    Dialogs.QueueSearchDialog {
        id: queueSearchDialog
        uiBridge: root.uiBridge
        openProperties: root.openProperties
        uiPalette: root.uiPalette
        windowRoot: root
        anchorItem: transportBar
        showQueueRow: root.showQueueRow
        focusQueue: function() {
            if (queueController.view) {
                queueController.view.forceActiveFocus(Qt.OtherFocusReason)
            }
        }
        snappyScrollFlickDeceleration: root.snappyScrollFlickDeceleration
        snappyScrollMaxFlickVelocity: root.snappyScrollMaxFlickVelocity
    }

    Dialogs.PropertiesDialog {
        id: propertiesDialog
        uiBridge: root.uiBridge
        propertiesApi: root.propertiesApi
        uiPalette: root.uiPalette
        windowRoot: root
    }

    Dialogs.DiagnosticsDialog {
        id: diagnosticsDialog
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        windowRoot: root
    }

    Dialogs.RecentErrorsDialog {
        id: recentErrorsDialog
        objectName: "recentErrorsDialog"
        parent: root.recentErrorsHost
        errorController: errorController
        uiPalette: root.uiPalette
        windowRoot: root
        uiBridge: root.uiBridge
        showInQueue: root.showQueuePath
        showInLibrary: function(path) { libraryController.showTrackInLibrary(path) }
        openLibrarySettings: function() { preferencesDialog.openLibraryPage() }
        openLastFmSettings: function() { preferencesDialog.openLastFmPage() }
        openDiagnostics: root.openDiagnostics
    }

    Platform.FileDialog {
        id: savePlaylistDialog
        objectName: "savePlaylistDialog"
        title: I18n.i18nc("@title:window", "Save Queue as Playlist")
        fileMode: Platform.FileDialog.SaveFile
        defaultSuffix: "m3u8"
        nameFilters: [I18n.i18nc("@item:inlistbox file type filter; keep the pattern in parentheses",
            "M3U8 Playlist (%1)", "*.m3u8")]
        onAccepted: uiBridge.saveQueueAsPlaylist(file)
    }

    Platform.FileDialog {
        id: externalFileDialog
        objectName: "externalFileDialog"
        title: pendingFileDialogContext === "open"
            ? I18n.i18nc("@title:window", "Open Files")
            : I18n.i18nc("@title:window", "Add Files")
        fileMode: Platform.FileDialog.OpenFiles
        readonly property string audioPatterns: "*.mp3 *.flac *.m4a *.aac *.ogg *.mogg *.opus *.wav *.ac3 *.dts"
            + " *.aif *.aiff *.aifc *.wv *.ape *.wma *.mka *.m4b *.au"
        readonly property string videoPatterns: "*.mkv *.mp4 *.mov *.webm *.avi"
        nameFilters: [
            I18n.i18nc("@item:inlistbox file type filter; keep the patterns in parentheses",
                "Media and Playlist Files (%1)", externalFileDialog.audioPatterns + " "
                    + externalFileDialog.videoPatterns + " *.m3u *.m3u8"),
            I18n.i18nc("@item:inlistbox file type filter; keep the patterns in parentheses",
                "Audio Files (%1)", externalFileDialog.audioPatterns),
            I18n.i18nc("@item:inlistbox file type filter; keep the patterns in parentheses",
                "Video Files (%1)", externalFileDialog.videoPatterns),
            I18n.i18nc("@item:inlistbox file type filter; keep the patterns in parentheses",
                "Playlist Files (%1)", "*.m3u *.m3u8"),
            I18n.i18nc("@item:inlistbox file type filter; keep the patterns in parentheses",
                "All Files (%1)", "*")
        ]
        onAccepted: {
            const localPaths = PathUtils.fileDialogPaths(externalFileDialog)
            root.submitExternalImport(localPaths, pendingFileDialogContext === "open")
            pendingFileDialogContext = ""
        }
        onRejected: pendingFileDialogContext = ""
    }

    Platform.FolderDialog {
        id: scanFolderDialog
        objectName: "scanFolderDialog"
        // Over Configure Ferrous while it is open, which blocks the main
        // window.
        parentWindow: preferencesDialog.visible ? preferencesDialog : root
        title: pendingFolderDialogContext === "append-external-folder"
            ? I18n.i18nc("@title:window", "Add Folder to Queue")
            : I18n.i18nc("@title:window", "Add Library Folder")
        onAccepted: root.takeChosenFolder(PathUtils.folderDialogPath(scanFolderDialog))
        onRejected: pendingFolderDialogContext = ""
    }

    // A split handle: a 1 px seam, grabbable a few pixels either side.
    // Locked (View › Lock Panes), the pointer finds none of it: the split
    // view neither drags it nor shows its resize cursor over it.
    Component {
        id: seamHandle

        Rectangle {
            id: seam
            objectName: "seamHandle"
            // How far across the pointer finds it: as wide as a queue
            // column's divider, less a pixel to centre it on the seam.
            readonly property int grab: windowLayoutController.panesLocked
                ? 0
                : Kirigami.Units.largeSpacing - 1
            implicitWidth: 1
            implicitHeight: 1
            color: seam.SplitHandle.pressed ? root.uiPalette.focusRing : root.uiPalette.seam
            containmentMask: grabZone

            // The grab, centred on the seam, with the split's resize cursor.
            // Wherever the pointer is outside an item and its children lie
            // inside it, Qt passes over the item before it asks its mask. A
            // mask alone left the seam so: a press across the grab took the
            // handle (the split view asks the mask), but the resize cursor
            // showed only on the seam and the pixel beside it (#985). As a
            // child with a cursor that reaches outside the seam, the grab
            // has Qt ask the mask. It takes no buttons and no hover: presses
            // go to the handle, and the panes under it keep their hover.
            MouseArea {
                id: grabZone
                readonly property bool across: seam.width > seam.height
                x: grabZone.across ? 0 : (seam.width - width) / 2
                y: grabZone.across ? (seam.height - height) / 2 : 0
                width: grabZone.across ? seam.width : seam.grab
                height: grabZone.across ? seam.grab : seam.height
                enabled: seam.grab > 0
                acceptedButtons: Qt.NoButton
                hoverEnabled: false
                cursorShape: grabZone.across ? Qt.SplitVCursor : Qt.SplitHCursor
            }
        }
    }

    // ToolTip.text shows in one tooltip of the engine's, whose label the
    // style leaves AutoText: it turns plain before any text reaches it.
    Item {
        visible: false
        Component.onCompleted: PlainText.apply(ToolTip.toolTip.contentItem, ToolTip.toolTip)
    }

    footer: Panes.StatusBar {
        objectName: "statusBar"
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        themeIsDark: root.themeIsDark
        errorController: errorController
        issuesOpen: recentErrorsDialog.visible
        tagLoadPending: root.tagEditorApi.loading === true
            && !tagEditorDialog.visible
        onLastFmSettingsRequested: preferencesDialog.openLastFmPage()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Components.PlainInlineMessage {
            objectName: "backendStoppedMessage"
            Layout.fillWidth: true
            type: Kirigami.MessageType.Error
            showCloseButton: false
            visible: root.backendStopped
            message: root.uiBridge.backendFailure || ""
        }

        Panes.TransportBar {
            id: transportBar
            objectName: "transportBar"
            Layout.fillWidth: true
            enabled: !root.backendStopped
            uiBridge: root.uiBridge
            uiPalette: root.uiPalette
            previousAction: previousAction
            playAction: playAction
            pauseAction: pauseAction
            stopAction: stopAction
            nextAction: nextAction
            playPauseAction: playPauseAction
            muteAction: muteAction
            playPauseCanAct: root.playPauseCanAct
            stopCanAct: root.stopCanAct
            previousCanAct: root.skipCanAct
            nextCanAct: root.skipCanAct
            volumeMuted: playbackController.volumeMuted
            mutedVolume: playbackController.rememberedVolumeBeforeMute
            keyboardSeekStepSeconds: root.keyboardSeekStepSeconds
            displayedPositionSeconds: playbackController.positionSeconds
            currentPositionSeconds: playbackController.currentPositionSeconds
            positionText: playbackController.positionText
            positionSecond: playbackController.positionSecond
            toggleMutedVolume: playbackController.toggleMutedVolume
            setAppVolume: playbackController.setAppVolume
            normalizedVolumeValue: playbackController.normalizedVolumeValue
            seekCommitted: playbackController.seekCommitted
            viewPlot: visualizationSurface.viewBandPlot
        }

        // The first of the four seams: between the transport's chrome and
        // the content. The status bar draws the last, and the split handles
        // the two between the panes.
        Rectangle {
            id: transportSeam
            objectName: "transportSeam"
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: root.uiPalette.chromeLine
        }

        SplitView {
            id: mainSplit
            objectName: "mainSplit"
            Layout.fillWidth: true
            Layout.fillHeight: true
            enabled: !root.backendStopped
            orientation: Qt.Horizontal
            handle: seamHandle

            // A drag of a handle sets the share the pane keeps as the window
            // is resized.
            onResizingChanged: {
                if (!resizing) {
                    windowLayoutController.noteSidebarWidth(sidebarPane.width, mainSplit.width)
                }
            }

            Panes.SidebarPane {
                id: sidebarPane
                objectName: "sidebarPane"
                controller: libraryController
                uiBridge: root.uiBridge
                libraryModel: root.libraryTreeModel
                uiPalette: root.uiPalette
                splitPreferredWidth: windowLayoutController.sidebarWidth(
                    mainSplit.width,
                    sidebarPane.SplitView.minimumWidth,
                    rightSplit.SplitView.minimumWidth + root.splitHandleAllowance,
                    windowLayoutController.sidebarDefaultWidth(
                        mainSplit.width, root.uiPalette.fontScale, root.uiPalette.gridUnit,
                        queuePane.widthWithAllColumns + root.splitHandleAllowance))
                minimumWidth: windowLayoutController.sidebarMinimumWidth(root.uiPalette.fontScale)
                replaceFromItunesAction: replaceFromItunesAction
                currentTrackItunesArtworkDisabledReason: viewerController.currentTrackItunesArtworkDisabledReason
                openAlbumArtViewer: viewerController.openAlbumArtViewer
                snappyScrollFlickDeceleration: root.snappyScrollFlickDeceleration
                snappyScrollMaxFlickVelocity: root.snappyScrollMaxFlickVelocity
                addLibraryFolderAction: addLibraryFolderAction
                errorController: errorController
            }

            SplitView {
                id: rightSplit
                objectName: "rightSplit"
                orientation: Qt.Vertical
                handle: seamHandle
                SplitView.fillWidth: true
                SplitView.minimumWidth: queuePane.minimumContentWidth

                onResizingChanged: {
                    if (!resizing) {
                        windowLayoutController.noteQueueHeight(queuePane.height, rightSplit.height)
                    }
                }

                Panes.QueuePane {
                    id: queuePane
                    objectName: "mainQueuePane"
                    controller: queueController
                    uiBridge: root.uiBridge
                    uiPalette: root.uiPalette
                    preferredHeight: windowLayoutController.queueHeight(
                        rightSplit.height,
                        queuePane.SplitView.minimumHeight,
                        spectrogramPane.SplitView.minimumHeight + root.splitHandleAllowance,
                        windowLayoutController.queueDefaultHeight(
                            rightSplit.height, root.uiPalette.rowHeight),
                        queuePane.listTop,
                        queuePane.rowPitch)
                    playlistIndicatorColumnWidth: root.playlistIndicatorColumnWidth
                    playlistOrderColumnWidth: root.playlistOrderColumnWidth
                    playlistOrderText: FormatUtils.playlistOrderText
                    libraryController: libraryController
                    moveUpKeyHint: moveTrackUpAction.primaryKeyBinding
                    moveDownKeyHint: moveTrackDownAction.primaryKeyBinding
                    snappyScrollFlickDeceleration: root.snappyScrollFlickDeceleration
                    snappyScrollMaxFlickVelocity: root.snappyScrollMaxFlickVelocity
                    droppedExternalPaths: PathUtils.droppedExternalPaths
                    errorController: errorController
                    addLibraryFolderAction: addLibraryFolderAction
                    // What the narrow window, 1000 px wide, leaves the queue
                    // beside the sidebar at its minimum.
                    minimumWidthLimit: root.narrowWindowWidth - sidebarPane.SplitView.minimumWidth
                        - root.splitHandleAllowance
                }

                Panes.SpectrogramPane {
                    id: spectrogramPane
                    objectName: "spectrogramPane"
                    SplitView.fillWidth: true
                    SplitView.fillHeight: true
                    SplitView.minimumHeight: root.visualizationMinimumHeight
                    openViewer: viewerController.openSpectrogramViewer
                    uiPalette: root.uiPalette
                    visualizationMode: viewerController.shownMode
                    visualization: visualizationSurface
                    // Under the viewer in this window, which fades in over
                    // the pane; the one over the whole screen covers it.
                    // Only while that viewer is in the window: a popup that
                    // closes on its own, as on Escape, leaves the window
                    // before the viewer is closed, and the frame, still
                    // referring to the visualization in it, kept it in this
                    // window by Qt's count alone. Taken back to the pane,
                    // it then had no window once the frame let it go, and
                    // the pane drew nothing (#978).
                    keepsLastFrame: viewerController.spectrogramViewerOpen
                        && !root.useWholeScreenViewerMode
                        && spectrogramViewerShell.popupInWindow
                        && spectrogramPane.canKeepLastFrame
                }
            }
        }
    }

    Item {
        id: visualizationSurface
        objectName: "visualizationSurface"
        // The fullscreen window is made as the viewer first opens, so for a
        // moment it may not be there yet: the views stay where they are
        // until it is, rather than leave every window.
        // The viewer in the main window takes them once the pane has kept
        // their last frame, which it shows under the viewer as that fades
        // in. The whole-screen window takes them only once that frame no
        // longer refers to them, as it would keep them in this window; the
        // pane lets them go as soon as it keeps no frame.
        // Closed, the viewer in the main window keeps their last frame as it
        // fades out, and gives them back to the pane once it has;
        // it too keeps them out of the whole-screen window while its frame
        // refers to them.
        parent: viewerController.spectrogramViewerOpen
            ? (root.useWholeScreenViewerMode
                ? (spectrogramPane.holdsVisualization || spectrogramViewerShell.holdsVisualization
                    ? spectrogramPane.hostItem
                    : (spectrogramViewerShell.windowHost || spectrogramPane.hostItem))
                : (spectrogramPane.lastFrameKept || !spectrogramPane.canKeepLastFrame
                    ? spectrogramViewerShell.popupHost
                    : spectrogramPane.hostItem))
            : (spectrogramViewerShell.keepsVisualization
                ? spectrogramViewerShell.popupHost
                : spectrogramPane.hostItem)
        visible: parent !== null
        anchors.fill: parent
        // Whether a viewer shows them: where they are, not whether a viewer
        // is open, so that the pane's last frame is laid out as the pane
        // showed it.
        readonly property bool inViewer: visualizationSurface.parent !== spectrogramPane.hostItem
        // Whether the viewer over the whole screen shows them, where their
        // text is on its strip's type scale.
        readonly property bool inFullscreenViewer: spectrogramViewerShell.windowHost !== null
            && visualizationSurface.parent === spectrogramViewerShell.windowHost
        // What the plot keeps clear of in its top right corner: the mode
        // switch in the pane, and in a viewer the plate of its own controls.
        readonly property size reservedCorner: visualizationSurface.inViewer
            ? spectrogramViewerShell.reservedCorner
            : Qt.size(plotLayer.reservedCorner.width - plotLayer.meterWidth, plotLayer.reservedCorner.height)
        readonly property bool spectrogramShown: viewerController.shownMode !== 1
        // Whether the shown plot draws nothing of another size: the
        // spectrogram's canvas is rasterized for its size and zoom (its
        // canvasCurrent); the waveform draws at its size at once, and
        // covers the spectrogram once it has come in. The viewer in the
        // main window reveals the plot only then.
        readonly property bool plotCurrent: spectrogramSurface.canvasCurrent
            || (!visualizationSurface.spectrogramShown && !visualizationSurface.modeSwitching)
        // Whether the plot's ground is at rest, the indigo, or the black
        // floor: the lanes' (SpectrogramSurface's groundAtRest), which the
        // pane, the viewer and the level meter follow.
        readonly property bool groundAtRest: spectrogramSurface.groundAtRest

        // The mode switch (#373 Motion): a cross-fade over shortDuration
        // from the click, the plot that shows whole staying on screen until
        // the chosen one does; the labels, the switch and the meter stay
        // put. With animations off the chosen one shows at once.
        // The waveform is always over the spectrogram: it fades in over it,
        // and back to the spectrogram it fades out from over it. The
        // spectrogram stays live and whole under the waveform, taking no
        // input: hidden, it gave its analysis and columns up, so that shown
        // again it waited about 250 ms for a fresh session's columns to
        // fill its view. Kept live, its view is drawn when it is chosen,
        // and it shows at the click. Kept whole too, it is drawn on every
        // frame under the opaque waveform, so the click starts nothing for
        // it: at 0 under the waveform its whole tree was left out of the
        // scene's rendering, and the first frame of the fade back had to
        // take it in again and draw it into a layer of its own, the one
        // frame that, on a busy machine, held the plot 80 to 140 ms after
        // the switch had changed. The two ways blend alike: the
        // spectrogram coming in at x over the waveform is the waveform
        // going out to 1 - x over it. The waveform comes in once
        // it has drawn its first frame of the track's detail
        // (`pictureReady`), at 0 over the spectrogram until then (it
        // faded in from the click, and its per-channel lanes, which wait
        // for their detail, were an empty floor for 80 to 170 ms). Hidden,
        // it keeps the detail it has, and fetches the detail of a new track's
        // lanes once its overview comes, so that frame is the first one after
        // the click, from a track's first switch on.
        readonly property int chosenMode: viewerController.shownMode === 1 ? 1 : 0
        // The plot that shows whole, under the chosen one while it comes in.
        property int settledMode: -1
        // How far the chosen plot has come in over the settled one.
        property real modeFade: 0
        // Read through functions, so that a handler sees them as they are now
        // rather than as a binding last left them.
        function isModeSwitching() {
            return visualizationSurface.settledMode >= 0
                && visualizationSurface.chosenMode !== visualizationSurface.settledMode
        }
        function plotAwaitsData(mode) {
            return mode === 0 ? spectrogramSurface.awaitingData : waveformSurface.awaitingData
        }
        // Whether `mode`'s plot can come in: the waveform once it has its
        // data and has drawn it; the spectrogram, kept live, at once, with
        // its view as it has drawn it: whole, unless no session has filled
        // it yet, as right after a track starts, when its columns come in
        // as they would were it shown.
        function plotCanComeIn(mode) {
            return mode === 0 || (!waveformSurface.awaitingData && waveformSurface.pictureReady)
        }
        // Whether the chosen plot still waits for its data while the one
        // before has some to show. Without a track to wait for, or with
        // nothing to show before either, it shows at once.
        function chosenPlotWaits() {
            return visualizationSurface.isModeSwitching()
                && plotLayer.trackLoaded
                && !visualizationSurface.plotCanComeIn(visualizationSurface.chosenMode)
                && !visualizationSurface.plotAwaitsData(visualizationSurface.settledMode)
        }
        readonly property bool modeSwitching: visualizationSurface.isModeSwitching()
        // What the switch follows: the mode chosen, and whether each plot
        // has data to show. Not what it sets itself, so that settling in a
        // handler of it is no binding loop.
        readonly property var modeInputs: [visualizationSurface.chosenMode, plotLayer.trackLoaded,
            spectrogramSurface.awaitingData, waveformSurface.awaitingData]
        readonly property NumberAnimation modeFadeAnimation: NumberAnimation {
            objectName: "visualizationModeFade"
            target: visualizationSurface
            property: "modeFade"
            from: 0
            to: 1
            duration: Kirigami.Units.shortDuration
            easing.type: Easing.OutCubic
            onFinished: visualizationSurface.settleMode()
        }
        function settleMode() {
            visualizationSurface.modeFadeAnimation.stop()
            visualizationSurface.settledMode = visualizationSurface.chosenMode
            visualizationSurface.modeFade = 0
        }
        function followMode() {
            if (!visualizationSurface.isModeSwitching()) {
                // Back to the plot that showed whole: the other goes.
                visualizationSurface.modeFadeAnimation.stop()
                visualizationSurface.modeFade = 0
            } else if (visualizationSurface.chosenPlotWaits()) {
                visualizationSurface.modeFadeAnimation.stop()
                visualizationSurface.modeFade = 0
            } else if (Kirigami.Units.shortDuration <= 0) {
                visualizationSurface.settleMode()
            } else if (!visualizationSurface.modeFadeAnimation.running) {
                visualizationSurface.modeFadeAnimation.start()
            }
        }
        onModeInputsChanged: visualizationSurface.followMode()
        // The waveform's first frame of the track, which lets it come in.
        // It gives its picture up when the switch hides it, so this is a
        // handler of its own rather than one of modeInputs.
        Connections {
            target: waveformSurface
            function onPictureReadyChanged() {
                if (waveformSurface.pictureReady) {
                    visualizationSurface.followMode()
                }
            }
        }
        Component.onCompleted: {
            visualizationSurface.settledMode = visualizationSurface.chosenMode
        }
        // Whether `mode`'s plot shows: chosen, coming in or whole, or
        // settled while the other comes in. The chosen plot's shows
        // whatever has settled, and reads nothing of it: showing it can
        // settle the switch (the waveform's picture, kept while it was
        // hidden, is ready as it shows, and with no fade that settles), and
        // reading settledMode would make its visible depend on itself.
        function plotShown(mode) {
            return visualizationSurface.chosenMode === mode || visualizationSurface.settledMode === mode
        }
        // The waveform over the spectrogram: coming in at how far the fade
        // has come, or going out from it as the spectrogram comes in; whole
        // when it is settled. (The spectrogram is always whole under it.)
        readonly property real waveformOpacity: !visualizationSurface.modeSwitching ? 1
            : (visualizationSurface.chosenMode === 1 ? visualizationSurface.modeFade
                                                     : 1 - visualizationSurface.modeFade)
        // One playhead through the switch (both showed at once): the settled
        // plot's goes once the chosen one, with its own, has come in at all.
        // Until then, the chosen plot is at 0, and the settled one keeps it.
        function playheadShown(mode) {
            return !(visualizationSurface.modeSwitching && visualizationSurface.modeFade > 0
                && visualizationSurface.settledMode === mode)
        }

        // Each plot reports 100% at the same time scale, even though
        // the waveform stores its zoom relative to the whole track.
        readonly property real zoomLevel: visualizationSurface.spectrogramShown
            ? spectrogramSurface.zoomLevel / spectrogramSurface.defaultZoomLevel
            : waveformSurface.waveformItem.zoomLevel / visualizationSurface.defaultWaveformZoom

        // A wheel round trip can return to 100% with a rounding error.
        function isZoomed(relativeZoom) {
            return Math.abs(relativeZoom - 1.0) > 0.001
        }
        readonly property bool zoomed: visualizationSurface.isZoomed(visualizationSurface.zoomLevel)

        // The shown plot's pointer, for the areas over it that take a press
        // for the focus, which would show an arrow of their own.
        readonly property int pointerCursorShape: visualizationSurface.spectrogramShown
            ? spectrogramSurface.pointerCursorShape
            : waveformSurface.pointerCursorShape

        // Through a switch the band follows the plot whose playhead shows.
        // Use the waveform's displayed span, since a zoom out waits for
        // detail. Neither the default view nor the whole track needs a band.
        readonly property int viewBandMode: visualizationSurface.modeSwitching
            && visualizationSurface.modeFade <= 0
            ? visualizationSurface.settledMode : visualizationSurface.chosenMode
        readonly property bool viewZoomed: {
            if (visualizationSurface.viewBandMode === 0)
                return visualizationSurface.isZoomed(spectrogramSurface.zoomLevel / spectrogramSurface.defaultZoomLevel)
            const wave = waveformSurface.waveformItem
            const span = wave.visibleEndSeconds - wave.visibleStartSeconds
            return span > 0 && span < wave.durationSeconds
                && visualizationSurface.isZoomed(wave.durationSeconds / span / visualizationSurface.defaultWaveformZoom)
        }
        readonly property QtObject viewBandPlot: !visualizationSurface.viewZoomed ? null
            : visualizationSurface.viewBandMode === 0
                ? spectrogramSurface.viewPlot
                : waveformSurface.waveformItem
        // A deliberate reset returns the paired plots to their defaults.
        // Simply entering a different viewer or starting another track
        // does not reset a zoom chosen in the other plot.
        property real wholeTrackPlay: -1
        function resetZoom() {
            visualizationSurface.wholeTrackPlay = -1
            if (visualizationSurface.spectrogramShown)
                spectrogramSurface.resetZoom()
            else
                spectrogramSurface.chooseZoom(0)
            waveformSurface.waveformItem.followPlayhead()
            visualizationSurface.applyDefaultWaveformZoom()
        }

        // Whether the shown plot stays where a middle-drag panned it rather
        // than following the playhead: the waveform, or the centered
        // spectrogram.
        readonly property bool detached: visualizationSurface.spectrogramShown
            ? spectrogramSurface.detached
            : waveformSurface.waveformItem.detached

        // Whether autoscroll moves the shown plot.
        readonly property bool autoscrolling: visualizationSurface.spectrogramShown
            ? spectrogramSurface.autoscrolling
            : waveformSurface.waveformItem.autoscrolling
        // Whether a middle-drag pans it.
        readonly property bool panning: visualizationSurface.spectrogramShown
            ? spectrogramSurface.panning
            : waveformSurface.panning
        // Whether a middle press holds it, from the press to the release:
        // it leads to a pan or to autoscroll.
        readonly property bool panPressed: visualizationSurface.spectrogramShown
            ? spectrogramSurface.panPressed
            : waveformSurface.panPressed
        readonly property point panScenePosition: visualizationSurface.spectrogramShown
            ? spectrogramSurface.panScenePosition
            : waveformSurface.panScenePosition
        // Whether the user moved the view and it stays there, which the zoom
        // plate and the viewers' controls say; never while autoscroll runs,
        // whose cursor is its only indicator (#655). A centered spectrogram
        // that follows again shows the moved view until its new canvas lands:
        // the corner says so until the frame that shows the view following.
        readonly property bool viewMoved: (visualizationSurface.detached
                || (visualizationSurface.spectrogramShown && spectrogramSurface.showsMovedView))
            && !visualizationSurface.autoscrolling
        // Follow Playhead's shortcut, as the user reads it, or "".
        readonly property string followShortcut: followPlayheadAction.keyBindings.length > 0
            ? StandardKeys.nativeText(followPlayheadAction.keyBindings[0])
            : ""

        // View › Follow Playhead: the shown plot follows the playhead again.
        function followPlayhead() {
            if (visualizationSurface.spectrogramShown) {
                spectrogramSurface.followPlayhead()
            } else {
                waveformSurface.waveformItem.followPlayhead()
            }
        }
        // Wheeling out to the whole track is an explicit choice for
        // this play. A replay can have the same path and duration.
        Connections {
            target: waveformSurface.waveformItem
            function onWheelZoomed() {
                const level = waveformSurface.waveformItem.zoomLevel
                visualizationSurface.wholeTrackPlay = level === 1 ? root.uiBridge.currentPlaySerial : -1
                if (!visualizationSurface.zoomed)
                    visualizationSurface.lastDefaultWaveformZoom = level
                if (level === 1 || !visualizationSurface.zoomed)
                    spectrogramSurface.chooseZoom(0)
            }
        }

        // Use the same initial span whether the waveform is already on
        // screen or preparing the first detail window while hidden.
        readonly property real defaultWaveformZoom: {
            const spectrum = spectrogramSurface.viewPlot
            if (!spectrum || !plotLayer.trackLoaded || spectrum.width <= 0 || spectrum.sampleRateHz <= 0)
                return 1
            // A stretched spectrum fits all its FFT windows. Fit all
            // samples too, including the tail past the last window center.
            if (spectrum.defaultZoomLevel > 1)
                return 1
            const span = spectrum.spanAtZoom(1)
            return span > 0 ? Math.max(1, waveformSurface.waveformItem.durationSeconds / span) : 1
        }
        property real lastDefaultWaveformZoom: 1
        function applyDefaultWaveformZoom() {
            const wave = waveformSurface.waveformItem
            wave.zoomLevel = visualizationSurface.defaultWaveformZoom
            visualizationSurface.lastDefaultWaveformZoom = wave.zoomLevel
        }
        function useDefaultScale() {
            const wave = waveformSurface.waveformItem
            const relativeZoom = wave.zoomLevel / visualizationSurface.lastDefaultWaveformZoom
            if (visualizationSurface.wholeTrackPlay !== root.uiBridge.currentPlaySerial
                    && (wave.zoomLevel === 1 || !visualizationSurface.isZoomed(relativeZoom)))
                visualizationSurface.applyDefaultWaveformZoom()
        }
        readonly property var waveformScaleInputs: [visualizationSurface.defaultWaveformZoom,
            root.uiBridge.currentPlaySerial]
        onWaveformScaleInputsChanged: visualizationSurface.useDefaultScale()

        // Switch in seconds. A waveform's 1× is the track, a spectrogram's
        // is a fixed time per pixel. Even the initial spectrum has a span
        // to transfer. Rolling always ends at the playhead.
        onSpectrogramShownChanged: {
            const spectrum = spectrogramSurface.viewPlot
            const wave = waveformSurface.waveformItem
            if (!spectrum || !wave)
                return
            const toSpectrum = visualizationSurface.spectrogramShown
            const from = toSpectrum ? wave : spectrum
            const center = from.detached ? (from.visibleStartSeconds + from.visibleEndSeconds) / 2 : NaN
            const duration = wave.durationSeconds
            const reference = spectrum.spanAtZoom(1)
            if (duration > 0 && reference > 0 && plotLayer.trackLoaded) {
                const requested = reference * wave.zoomLevel / duration
                const span = spectrum.spanAtZoom(spectrum.zoomLevel)
                if (toSpectrum) {
                    const projected = Math.max(spectrum.minimumZoomLevel(),
                        Math.min(spectrum.maximumZoomLevel, requested))
                    // A round trip through the waveform need not restart
                    // analysis just to round the zoom to a whole sample hop.
                    if (wave.zoomLevel > 1 && visualizationSurface.isZoomed(wave.zoomLevel / visualizationSurface.defaultWaveformZoom)
                            && spectrum.spanAtZoom(projected) !== span) {
                        spectrogramSurface.chooseZoom(projected)
                    }
                    spectrum.centerViewOn(center)
                } else if (!spectrogramSurface.zoomChosen && !isFinite(center)) {
                    visualizationSurface.useDefaultScale()
                } else {
                    // A round trip through either limit preserves the wider
                    // or finer waveform view that the spectrogram cannot show.
                    const minimum = spectrum.minimumZoomLevel()
                    const beyondLimit = wave.zoomLevel > 1
                        && ((requested > spectrum.maximumZoomLevel && spectrum.zoomLevel === spectrum.maximumZoomLevel)
                            || (requested < minimum && spectrum.zoomLevel === minimum))
                    if (!beyondLimit)
                        wave.zoomLevel = duration / span
                    wave.centerViewOn(center)
                }
            }
            from.followPlayhead()
        }

        // The pointer over the visualization, its plot or anything on it,
        // for the plot layer's mode switch. On this parent, it leaves the
        // plot its own hover.
        HoverHandler {
            id: visualizationHover
        }

        Viewers.SpectrogramSurface {
            id: spectrogramSurface
            objectName: "mainSpectrogramSurface"
            Accessible.role: Accessible.Graphic
            paired: viewerController.spectralMode >= 2
            Accessible.name: viewerController.spectralMode === 2 ? I18n.i18nc("@label", "Spectral Pan")
                : viewerController.spectralMode === 3 ? I18n.i18nc("@label", "Spectral Phase")
                : I18n.i18nc("@label", "Spectrogram")
            Accessible.description: paired ? I18n.i18nc("@info", "Color indicates frequency and brightness indicates signal strength.")
                : I18n.i18nc("@info", "Frequencies of the playing track over time")
            anchors.fill: parent
            plotWidth: plotLayer.plotWidth
            textScale: plotLayer.textScale
            // Live and whole under the waveform while it shows, so that its
            // analysis runs and its view is drawn for the switch back, and
            // nothing of it is to start at the click; then it takes no
            // pointer or keys, and assistive technology skips it. Never
            // faded itself: the waveform fades over it.
            readonly property bool standby: !visualizationSurface.plotShown(0)
            enabled: !spectrogramSurface.standby
            Accessible.ignored: spectrogramSurface.standby
            playheadVisible: visualizationSurface.playheadShown(0)
            // Under the waveform, always.
            z: 0
            viewerMode: visualizationSurface.inViewer
            interactiveOverlaysVisible: spectrogramViewerShell.fullscreenControlsVisible
            interactiveOverlaysLevel: spectrogramViewerShell.fullscreenControlsLevel
            pointerActivity: spectrogramViewerShell.noteFullscreenPointerActivity
            reservedCorner: visualizationSurface.reservedCorner
            laneHeadBounds: plotLayer.lowestLaneHeadBounds
            laneHeadsFoot: plotLayer.laneHeadsFoot
            markerSeconds: plotLayer.cutSeconds
            crosshairLevel: scrub.engaged ? 0 : plotLayer.crosshairLevel
            uiBridge: root.uiBridge
            uiPalette: root.uiPalette
            clock: playbackController.playbackClock
            // A seek on the plot holds its lane heads as a pan does.
            seekCommitted: function(seconds) {
                plotLayer.plotSeeked()
                playbackController.seekCommitted(seconds)
            }
        }

        Viewers.WaveformSurface {
            id: waveformSurface
            objectName: "mainWaveformSurface"
            anchors.fill: parent
            plotWidth: plotLayer.plotWidth
            textScale: plotLayer.textScale
            visible: visualizationSurface.plotShown(1)
            opacity: visualizationSurface.waveformOpacity
            // Going out, it leaves the pointer and its hover to the
            // spectrogram under it.
            enabled: visualizationSurface.chosenMode === 1
            playheadVisible: visualizationSurface.playheadShown(1)
            viewerMode: visualizationSurface.inViewer
            // Over the spectrogram, always.
            z: 1
            // Its floor and lanes fade as one picture.
            layer.enabled: opacity > 0 && opacity < 1
            interactiveOverlaysVisible: spectrogramViewerShell.fullscreenControlsVisible
            interactiveOverlaysLevel: spectrogramViewerShell.fullscreenControlsLevel
            pointerActivity: spectrogramViewerShell.noteFullscreenPointerActivity
            reservedCorner: visualizationSurface.reservedCorner
            laneHeadBounds: plotLayer.lowestLaneHeadBounds
            markerSeconds: plotLayer.cutSeconds
            crosshairLevel: scrub.engaged ? 0 : plotLayer.crosshairLevel
            uiBridge: root.uiBridge
            uiPalette: root.uiPalette
            clock: playbackController.playbackClock
            // A seek on the plot holds its lane heads as a pan does.
            seekCommitted: function(seconds) {
                plotLayer.plotSeeked()
                playbackController.seekCommitted(seconds)
            }
        }

        Viewers.ScrubOverlay {
            id: scrub
            objectName: "plotScrub"
            z: 1.25
            width: plotLayer.plotWidth
            height: parent.height
            enabled: (!visualizationSurface.spectrogramShown || root.uiBridge.spectrogramDisplayMode === 1)
                && !visualizationSurface.panPressed && !visualizationSurface.autoscrolling
            bridge: root.uiBridge
            plot: visualizationSurface.spectrogramShown ? spectrogramSurface.viewPlot : waveformSurface.waveformItem
            colors: plotLayer.plotColors
            dark: visualizationSurface.spectrogramShown || waveformSurface._plotIsDark
            topInset: plotLayer.topInset
            cutSeconds: plotLayer.cutSeconds
            onEngagedChanged: if (engaged) plotLayer.plotSeeked()
        }

        // A press of any button, or the wheel, on the plot in the pane takes
        // the keyboard focus for the pane, then goes on to the plot, as the
        // viewers' press does; they have their own. Under the plot layer, so
        // that a click on one of its buttons leaves the focus to the button.
        // Being over the plot, it shows the plot's pointer.
        MouseArea {
            anchors.fill: parent
            z: 1.5
            enabled: !visualizationSurface.inViewer
            cursorShape: visualizationSurface.pointerCursorShape
            acceptedButtons: Qt.AllButtons
            onPressed: function(mouse) {
                spectrogramPane.takePlotFocus()
                mouse.accepted = false
            }
            onWheel: function(wheel) {
                spectrogramPane.takePlotFocus()
                wheel.accepted = false
            }
        }

        // The labels, the mode switch, the level meter and the states, over
        // whichever plot shows, in its colours.
        Viewers.PlotLayer {
            id: plotLayer
            openMixerViewer: viewerController.openSpectrogramViewer
            // Over both plots while one comes in over the other.
            z: 2
            anchors.fill: parent
            groundAtRest: visualizationSurface.groundAtRest
            uiBridge: root.uiBridge
            uiPalette: root.uiPalette
            clock: playbackController.playbackClock
            visualizationMode: viewerController.shownMode
            pairController: viewerController
            spectrum: spectrogramSurface.viewPlot
            pairCorner: visualizationSurface.reservedCorner
            setVisualizationMode: viewerController.setVisualizationMode
            controlsVisible: spectrogramViewerShell.fullscreenControlsVisible
            controlsLevel: spectrogramViewerShell.fullscreenControlsLevel
            controlsAutoHide: visualizationSurface.inViewer
            pointerActivity: spectrogramViewerShell.noteFullscreenPointerActivity
            topInset: spectrogramViewerShell.controlsTopInset
            textScale: visualizationSurface.inFullscreenViewer ? root.uiPalette.fullscreenTextScale : 1
            laneHeadInset: visualizationSurface.inFullscreenViewer && spectrogramViewerShell.stripTextInset >= 0
                ? spectrogramViewerShell.stripTextInset : plotLayer.plateInset
            laneCount: visualizationSurface.spectrogramShown
                ? spectrogramSurface.laneCount : waveformSurface.laneCount
            laneLabels: visualizationSurface.spectrogramShown
                ? spectrogramSurface.laneLabels : waveformSurface.laneLabels
            hoveredLane: scrub.engaged ? -1 : visualizationSurface.spectrogramShown
                ? spectrogramSurface.hoveredLane : waveformSurface.hoveredLane
            plotPointerOn: visualizationSurface.spectrogramShown
                ? spectrogramSurface.pointerOn : waveformSurface.pointerOn
            paneHovered: visualizationHover.hovered
            viewerPlateHovered: spectrogramViewerShell.cornerHovered
            pointerKnown: plotLayer.hoveredLane >= 0
            pointerPosition: plotLayer.mapFromItem(null, visualizationSurface.spectrogramShown
                ? spectrogramSurface.pointerScenePosition : waveformSurface.pointerScenePosition)
            analysing: visualizationSurface.spectrogramShown
                ? spectrogramSurface.awaitingData : waveformSurface.awaitingData
            markerX: visualizationSurface.spectrogramShown
                ? spectrogramSurface.markerX : waveformSurface.markerX
            // The plot whose playhead shows, which the lane heads dim for
            // as it crosses them.
            playheadPlot: visualizationSurface.viewBandMode === 0 ? spectrogramSurface.viewPlot
                : waveformSurface.waveformItem
            playheadSeconds: playbackController.playbackClock
                ? playbackController.playbackClock.positionSeconds : NaN
            openIssues: function() { errorController.historyRequested() }
            zoomLevel: visualizationSurface.zoomLevel
            resetZoom: visualizationSurface.resetZoom
            viewMoved: visualizationSurface.viewMoved
            viewAutoscrolling: visualizationSurface.autoscrolling
            frameInterval: windowPresence.screenRefreshRate > 0 ? 1000 / windowPresence.screenRefreshRate : 1000 / 60
            viewPanPressed: visualizationSurface.panPressed
            viewPanLetGoAt: plotLayer.mapFromItem(null, visualizationSurface.panScenePosition)
            followShortcut: visualizationSurface.followShortcut
            controlsInViewer: visualizationSurface.inViewer
        }
    }

    Viewers.SpectrogramViewerShell {
        id: spectrogramViewerShell
        mixer: plotLayer
        objectName: "spectrogramViewerShell"
        windowRoot: root
        uiPalette: root.uiPalette
        visualization: visualizationSurface
        viewerOpen: viewerController.spectrogramViewerOpen
        useWholeScreenViewerMode: root.useWholeScreenViewerMode
        titleText: root.titleFor(root.visualizationViewerName)
        closeViewer: viewerController.closeSpectrogramViewer
        visualizationMode: viewerController.shownMode
        pairAvailable: viewerController.pairAvailable
        setVisualizationMode: viewerController.setVisualizationMode
        displaySleepInhibitor: root.displaySleepInhibitorApi
        displaySleepInhibitionEnabled: root.uiBridge.preventDisplaySleepInFullscreen
        playbackPlaying: root.uiBridge.playbackState === "Playing"
        viewerActions: root.viewerActions
        errorController: errorController
        uiBridge: root.uiBridge
        positionText: playbackController.positionText
        meterWidth: plotLayer.meterWidth
        stripEnabled: root.uiBridge.showFullscreenTitleStrip
        zoomLevel: visualizationSurface.zoomLevel
        resetZoom: visualizationSurface.resetZoom
        viewMoved: visualizationSurface.viewMoved
        followShortcut: visualizationSurface.followShortcut
    }

    Dialogs.ItunesArtworkDialog {
        id: itunesArtworkDialog
        objectName: "itunesArtworkDialog"
        uiBridge: root.uiBridge
        uiPalette: root.uiPalette
        // Over the album art viewer while it is open over the whole screen,
        // as its own window; over the main window otherwise.
        windowRoot: albumArtViewerShell.wholeScreenOpen && albumArtViewerShell.fullscreenWindow
            ? albumArtViewerShell.fullscreenWindow
            : root
        openAlbumArtViewerForSuggestion: viewerController.previewSuggestion
        openAlbumArtViewerForCurrentArt: viewerController.previewCurrentArt
        endAlbumArtPreview: viewerController.endAlbumArtPreview
        previewHost: albumArtViewerShell.wholeScreenOpen && albumArtViewerShell.windowHost
            ? albumArtViewerShell.windowHost
            : root.overlayHost
    }

    Connections {
        target: viewerController

        function onAlbumArtPreviewClosed() {
            itunesArtworkDialog.showAgainAfterPreview()
        }
    }

    Viewers.AlbumArtViewerShell {
        id: albumArtViewerShell
        windowRoot: root
        viewerOpen: viewerController.albumArtViewerOpen
        useWholeScreenViewerMode: root.useWholeScreenViewerMode
        titleText: root.titleFor(root.albumArtViewerTitleName)
        closeViewer: viewerController.closeAlbumArtViewer
        toggleInfoVisible: function() {
            viewerController.toggleAlbumArtInfoVisible(albumArtViewerShell.focusFullscreen)
        }
        switchComparisonImage: viewerController.switchComparisonImage
        openContextMenu: function() { albumArtSurface.openContextMenu() }
        viewerActions: root.viewerActions
        errorController: errorController
        uiPalette: root.uiPalette
        uiBridge: root.uiBridge
        positionText: playbackController.positionText
        infoVisible: viewerController.albumArtInfoVisible
        infoReveal: albumArtSurface.infoReveal
        artCursorShape: albumArtSurface.pointerCursorShape
        infoWidth: albumArtSurface.infoWidth
        zoomLevel: albumArtSurface.zoom
        resetView: albumArtSurface.resetView
        previewActive: viewerController.albumArtPreviewActive
        stripEnabled: root.uiBridge.showFullscreenTitleStrip
    }

    // The viewer in the main window shows the art until it has faded out,
    // not only while it is open (the art went the moment the viewer
    // closed, and its black floor faded out alone).
    Viewers.AlbumArtSurface {
        id: albumArtSurface
        objectName: "albumArtSurface"
        parent: viewerController.albumArtViewerOpen
            ? (root.useWholeScreenViewerMode
                ? (albumArtViewerShell.windowHost || albumArtMainHost)
                : albumArtViewerShell.popupHost)
            : (albumArtViewerShell.popupShown ? albumArtViewerShell.popupHost : albumArtMainHost)
        visible: viewerController.albumArtViewerOpen || albumArtViewerShell.popupShown
        anchors.fill: parent
        viewerOpen: viewerController.albumArtViewerOpen
        viewerSource: viewerController.albumArtViewerSource
        infoVisible: viewerController.albumArtInfoVisible
        initialViewToken: viewerController.albumArtViewResetToken
        viewerDecodeWidth: root.albumArtViewerDecodeWidth
        viewerDecodeHeight: root.albumArtViewerDecodeHeight
        replaceFromItunesAction: replaceFromItunesAction
        currentTrackItunesArtworkDisabledReason: viewerController.currentTrackItunesArtworkDisabledReason
        closeViewer: viewerController.closeAlbumArtViewer
        focusFullscreen: albumArtViewerShell.focusFullscreen
        comparisonModeAvailable: viewerController.comparisonModeAvailable
        switchComparisonImage: viewerController.switchComparisonImage
        uiPalette: root.uiPalette
        fullscreen: root.useWholeScreenViewerMode
        fileInfo: viewerController.albumArtViewerFileInfo
        sourceKind: viewerController.albumArtSourceKind
        // Clear of the viewer's controls over the art, at any font: the plate
        // in the main window, or over the whole screen the title strip or,
        // with it turned off, the corner plate.
        infoTopInset: root.useWholeScreenViewerMode
            ? albumArtViewerShell.wholeScreenControlsBottom
            : albumArtViewerShell.popupControlsBottom
        controlsAxisInset: albumArtViewerShell.closeAxisInset
        controlsButtonSize: albumArtViewerShell.closeButtonSize
        previewActive: viewerController.albumArtPreviewActive
        previewLabel: viewerController.comparisonLabel
        previewHasCandidate: itunesArtworkDialog.previewShown && itunesArtworkDialog.previewIndex >= 0
        previewCanApply: itunesArtworkDialog.previewCandidateReady
        applyPreview: itunesArtworkDialog.applyPreviewedSuggestion
    }

    Item {
        id: albumArtMainHost
        visible: false
    }

    // Holds the current cover decoded as the album art viewer shows it, so
    // the viewer opens at once. Qt shares a decoded image only between
    // Images with the same source, sourceSize, device pixel ratio, fillMode
    // (Fit or Crop), autoTransform and sourceClipRect: keep these as in
    // AlbumArtSurface's Image, or the viewer decodes the cover again.
    Image {
        id: albumArtViewerPreloadImage
        objectName: "albumArtViewerPreloadImage"
        visible: false
        fillMode: Image.PreserveAspectFit
        asynchronous: true
        cache: true
        retainWhileLoading: true
        source: !viewerController.albumArtViewerOpen || viewerController.albumArtViewerShowsCurrentTrack
            ? (uiBridge.currentTrackCoverPath || "")
            : ""
        sourceSize.width: root.albumArtViewerDecodeWidth
        sourceSize.height: root.albumArtViewerDecodeHeight
    }

    // Set once the settings and the queue are saved for quitting, or the
    // user chose to quit without them, so that the window may close.
    property bool quitStateSettled: false
    // The request ID of the latest save attempt still waiting for its
    // answer, or 0. Only its answer settles quitting; the timeout only
    // shows the dialog, so a late answer still does.
    property real quitStateRequestId: 0

    onClosing: function(close) {
        if (!root.quitStateSettled) {
            // Closes again once the save has answered, while the window can
            // still show a failure.
            close.accepted = false
            if (root.quitStateRequestId !== 0) {
                return
            }
            // Unsaved tag edits are saved or dropped first; the tag editor
            // closes the window again once they are.
            if (!tagEditorDialog.prepareToQuit()) {
                root.bringWindowForward()
                return
            }
            root.saveStateBeforeClosing()
            return
        }
        uiBridge.shutdown()
    }

    function saveStateBeforeClosing() {
        // The library view is saved with the queue, and the window's layout
        // with the settings.
        libraryController.persistLibraryViewState()
        windowLayoutController.persist()
        quitStateSaveTimeout.restart()
        root.quitStateRequestId = uiBridge.saveStateBeforeQuit()
    }

    function finishStateSaveBeforeClosing(requestId, saved, failure) {
        if (requestId === 0 || requestId !== root.quitStateRequestId) {
            // An earlier attempt, superseded by a retry, or one the user
            // has stopped waiting for.
            return
        }
        root.forgetStateSaveBeforeClosing()
        if (saved) {
            quitSaveFailedDialog.dismiss()
            root.closeNow()
        } else {
            root.showQuitSaveFailedDialog(failure)
        }
    }

    // `failure` says what could not be saved and why, as BridgeClient's
    // quitSaveFailureMap gives it.
    function showQuitSaveFailedDialog(failure) {
        // The choice blocks the window, which takes no answer to the popup
        // meanwhile.
        recentErrorsDialog.close()
        quitSaveFailedDialog.failure = failure
        // The window first, then the dialog above it, which takes the
        // keyboard.
        root.bringWindowForward()
        quitSaveFailedDialog.open()
    }

    // A quit from outside the window, such as from the desktop's media
    // controls, can find it minimized or behind other windows. Dialogs that
    // quitting opens are above the window, so the window comes forward
    // too; window managers raise the window they activate. A fullscreen
    // viewer is a modal window over the main one, and the dialog would open
    // behind it, so the viewers close first.
    function bringWindowForward() {
        viewerController.closeAlbumArtViewer()
        viewerController.closeSpectrogramViewer()
        if (root.visibility === Window.Minimized || !root.visible) {
            if (windowLayoutController.maximizedWhenShown) {
                root.showMaximized()
            } else {
                root.showNormal()
            }
        }
        if (!root.active) {
            root.requestActivate()
        }
    }

    function forgetStateSaveBeforeClosing() {
        root.quitStateRequestId = 0
        quitStateSaveTimeout.stop()
    }

    function closeNow() {
        root.forgetStateSaveBeforeClosing()
        root.quitStateSettled = true
        root.close()
    }

    Timer {
        id: quitStateSaveTimeout
        objectName: "quitStateSaveTimeout"
        // Saving takes milliseconds. A backend that has not answered by then
        // may be stuck, and the user decides whether to wait or quit. The
        // window still closes if the answer is a success that comes later.
        interval: 5000
        onTriggered: root.showQuitSaveFailedDialog({ settings: true, queue: true, scrobbles: false,
                                                    cause: "notAnswered", detail: "" })
    }

    Dialogs.QuitSaveFailedDialog {
        id: quitSaveFailedDialog
        uiPalette: root.uiPalette
        windowRoot: root
        onRetryRequested: root.saveStateBeforeClosing()
        onQuitRequested: root.closeNow()
        // Escape keeps Ferrous open, so a late answer must not close it.
        onRejected: root.forgetStateSaveBeforeClosing()
    }

    Connections {
        target: uiBridge
        function onStateSaveFinished(requestId, saved, failure) {
            root.finishStateSaveBeforeClosing(requestId, saved, failure)
        }
        function onLibraryChanged() {
            libraryController.tryApplyPersistedViewState()
        }
        function onSnapshotChanged() {
            if (uiBridge.profileLogsEnabled) {
                const t0 = Date.now()
                playbackController.handleSnapshotChanged(
                    function() { spectrogramSurface.haltForCurrentMode() },
                    function(forceReset) { spectrogramSurface.resetForCurrentMode(forceReset) })
                const t1 = Date.now()
                viewerController.handleSnapshotChanged()
                const t2 = Date.now()
                queueController.handleBridgeSnapshotUpdate()
                const t3 = Date.now()
                const total = t3 - t0
                if (total >= 5)
                    console.warn("[qml-signal-profile] onSnapshotChanged total=" + total
                        + "ms playback=" + (t1-t0) + " viewer=" + (t2-t1)
                        + " queueUpdate=" + (t3-t2))
            } else {
                playbackController.handleSnapshotChanged(
                    function() { spectrogramSurface.haltForCurrentMode() },
                    function(forceReset) { spectrogramSurface.resetForCurrentMode(forceReset) })
                viewerController.handleSnapshotChanged()
                queueController.handleBridgeSnapshotUpdate()
            }
        }
        function onTrackIdentityChanged() {
            if (uiBridge.profileLogsEnabled) {
                const t0 = Date.now()
                playbackController.handleSnapshotChanged(
                    function() { spectrogramSurface.haltForCurrentMode() },
                    function(forceReset) { spectrogramSurface.resetForCurrentMode(forceReset) })
                const t1 = Date.now()
                queueController.handleBridgeSnapshotUpdate()
                const t2 = Date.now()
                const total = t2 - t0
                if (total >= 5)
                    console.warn("[qml-signal-profile] onTrackIdentityChanged total=" + total
                        + "ms playback=" + (t1-t0) + " queueUpdate=" + (t2-t1))
            } else {
                playbackController.handleSnapshotChanged(
                    function() { spectrogramSurface.haltForCurrentMode() },
                    function(forceReset) { spectrogramSurface.resetForCurrentMode(forceReset) })
                queueController.handleBridgeSnapshotUpdate()
            }
        }
        function onTrackMetadataChanged() {
            if (uiBridge.profileLogsEnabled) {
                const t0 = Date.now()
                viewerController.handleSnapshotChanged()
                const ms = Date.now() - t0
                if (ms >= 5)
                    console.warn("[qml-signal-profile] onTrackMetadataChanged viewer=" + ms + "ms")
            } else {
                viewerController.handleSnapshotChanged()
            }
        }
        function onPlaybackChanged() {
            playbackController.handlePlaybackChanged(
                function() { spectrogramSurface.haltForCurrentMode() },
                function(forceReset) { spectrogramSurface.resetForCurrentMode(forceReset) })
        }
        function onLibraryTreeFrameReceived(version, treeBytes) {
            libraryController.requestTreeApply(version, treeBytes || "")
        }
        function onLibraryRevealRequested(expandKeys, selectionKey) {
            libraryController.requestBridgeReveal(expandKeys || [], selectionKey || "")
        }
        function onGlobalSearchResultsChanged() {
            globalSearchController.syncSelectionAfterResultsChange()
        }
        function onBridgeError(message, category, severity, subject, detail, failedToPlay) {
            errorController.report(category, severity, subject, message, detail, failedToPlay)
        }
        function onBackendFailureChanged() {
            root.reportBackendFailure()
        }
    }

    Connections {
        target: root.tagEditorApi
        ignoreUnknownSignals: true
        // Through the bridge, which logs what Recent Issues shows.
        function onErrorReported(message) {
            root.uiBridge.reportUiError(
                ErrorUtils.CategoryTags, ErrorUtils.SeverityError, "", message)
        }
    }

    // Shown when the user asked the fullscreen viewer to keep the screen awake.
    Connections {
        target: root.displaySleepInhibitorApi
        ignoreUnknownSignals: true
        function onInhibitionFailed(message) {
            root.uiBridge.reportUiError(
                ErrorUtils.CategorySystem, ErrorUtils.SeverityWarning, "", message)
        }
    }

    Connections {
        target: libraryModel
        function onTreeApplied() {
            libraryController.finishPendingTreeApply()
            libraryController.tryApplyPersistedViewState()
        }
        function onNodeExpansionRequested(key, expanded) {
            uiBridge.setLibraryNodeExpanded(key, expanded)
        }
    }

    Dialogs.TagEditorDialog {
        id: tagEditorDialog
        tagEditorApi: root.tagEditorApi
        uiPalette: root.uiPalette
        windowRoot: root
        onQuitMayProceed: root.close()
    }

    // Recent Issues lists why the backend stopped, also when it stopped
    // before the window was made, as when it could not start at all.
    function reportBackendFailure() {
        const failure = root.uiBridge.backendFailure || ""
        if (failure.length > 0) {
            errorController.report(ErrorUtils.CategorySystem, ErrorUtils.SeverityError, "", failure)
        }
    }

    Component.onCompleted: {
        // Before the window shows, so its first frame has the bar it keeps.
        root.updateGlobalMenuBar()
        windowLayoutController.showWindow()
        root.reportBackendFailure()
        libraryController.requestTreeApply(uiBridge.libraryVersion, uiBridge.libraryTreeBinary || "")
        playbackController.initializeFromBridge()
        queueController.initializeFromBridge()
        libraryController.syncSelectionToVisibleRows()
        globalSearchController.syncSelectionAfterResultsChange()
    }
}
