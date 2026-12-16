// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import FerrousUi 1.0

SmokeBridgeState {
    id: root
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
    property string currentTrackAlbumArtist: ""
    property var currentTrackCoverNamed: undefined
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
    property bool profileLogsEnabled: false
    property bool globalSearchBusy: false
    property bool globalSearchModelRetained: false
    property bool globalSearchCanExpand: false
    property var globalSearchTotals: []
    property string globalSearchSuggestion: ""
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
    signal seekLanded(real seconds)
    signal queueChanged()
    signal lastFmScrobbleChanged()
    signal queueSearchChanged()
    signal queueUndoChanged()
    signal playNextChanged()
    signal savedWindowLayoutRead()
    function play() {}
    function pause() {}
    function stop() {}
    function next() {}
    function previous() {}
    function togglePlayPause() { ++toggleCount }
    property real playbackMarkerSeconds: -1
    function setPlaybackMarker(seconds) { playbackMarkerSeconds = seconds }
    property bool scrubbing: false
    function beginScrub(seconds, rate) {
        playbackMarkerSeconds = -1
        scrubStart = seconds
        scrubRate = rate
        scrubbing = true
        return true
    }
    function setScrubRate(rate) { scrubRate = rate }
    function endScrub() { scrubbing = false }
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
    // The module test compares these with BridgeClient::settingDefaults.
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
    function setQueueSearchQuery(query) { queueSearchQueries = queueSearchQueries.concat([query]) }
    function jumpToQueueRow(index) { queueCommands = queueCommands.concat(["jump to " + index]) }
    function removeAt(index) { queueCommands = queueCommands.concat(["remove " + index]) }
    function removeIndices(indices) {
        queueCommands = queueCommands.concat(["remove " + indices.join(",")])
    }
    function moveQueue(from, to) {}
    function clearQueue() { queueCommands = queueCommands.concat(["clear"]) }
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
    function playNextLibraryItems(items) { playedNextLibraryItems += 1 }
    function playNextTrack(path) {}
    function playNextAlbumByKey(artist, album) {}
    function playNextArtistByName(artist) {}
    function insertLibraryItems(items, row) {}
    function moveQueueRows(rows, before) {}
    function shiftQueueRows(rows, direction) {}
    function libraryAlbumCoverAt(index) { return "" }
    function libraryThumbnailSource(path, stamp) { return "" }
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
    function showTrackInLibrary(path) { shownInLibrary = shownInLibrary.concat([path]) }
    function setLibrarySortMode(mode) { librarySortMode = mode }
    function replaceRootByPath(path) {}
    function appendRootByPath(path) {}
    function expandGlobalSearch(rowType) {}
    function refreshEditedPaths(paths) {}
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
        const widths = Object.assign({}, root.queueColumnWidths)
        if (width > 0) {
            widths[column] = width
        } else {
            delete widths[column]
        }
        root.queueColumnWidths = widths
    }
    function setKeyboardShortcuts(shortcuts) {
        root.keyboardShortcuts = Object.assign({}, shortcuts)
        return true
    }
    function shutdown() {}
    signal stateSaveFinished(int requestId, bool saved, var failure)
    function saveStateBeforeQuit() {
        const requestId = ++root.lastStateSaveRequestId
        const failure = root.stateSaveFailure
        if (!root.holdStateSaveAnswers) {
            Qt.callLater(function() {
                root.stateSaveFinished(requestId, !failure, failure || ({}))
            })
        }
        return requestId
    }
    function clearDiagnostics() {}
    function reloadDiagnosticsFromDisk() {}
    function flushDiagnostics() {}
    function copyDiagnosticsWithoutPaths() {
        root.diagnosticsCopiesWithoutPaths += 1
    }
    // BridgeClient also logs it; there is no log here.
    function reportUiError(category, severity, subject, message) {
        root.bridgeError(message, category, severity, subject, "", false)
    }
    function toggleChannelMute(channelIndex) {}
    function soloChannel(channelIndex) {}
    function isChannelSilent(channelIndex) { return false }
    function setChannelButtonsVisibility(value) { channelButtonsVisibility = value }
}
