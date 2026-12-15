// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import FerrousUi 1.0
import "../logic/PathUtils.js" as PathUtils

QtObject {
    id: root

    required property var uiBridge
    property bool useWholeScreenViewerMode: false

    property int albumArtViewResetToken: 0
    property bool albumArtViewerOpen: false
    property bool albumArtInfoVisible: false
    property var albumArtViewerFileInfo: ({})
    property string albumArtViewerInfoSource: ""
    property string albumArtViewerSource: ""
    property bool albumArtViewerShowsCurrentTrack: true
    property bool comparisonModeAvailable: false
    property string comparisonCurrentSource: ""
    property string comparisonCurrentInfoSource: ""
    property string comparisonCandidateSource: ""
    property string comparisonCandidateInfoSource: ""
    property string comparisonLabel: ""
    property bool spectrogramViewerOpen: false
    // Set while the album art viewer shows a preview from Replace from
    // iTunes: a candidate, or the current art to compare it with. Closing
    // the viewer then goes back to the results, and the viewer shows what
    // it showed before the preview: nothing, or the current art.
    property bool albumArtPreviewActive: false
    property bool albumArtOpenBeforePreview: false
    property bool albumArtInfoVisibleBeforePreview: false
    // The viewer was closed during a preview, by Back to Results, Escape or
    // Close: the results show again.
    signal albumArtPreviewClosed()
    // Set while the viewer shows a cover applied from a preview to an album
    // playback had moved on from: the applied image, until the next play
    // starts, when the viewer follows playback again. The next play can be
    // of the same file, as with Repeat One, so plays are told apart by the
    // bridge's play serial, not by the track's path.
    property bool albumArtShowsAppliedCover: false
    property real albumArtAppliedDuringPlay: 0
    // Where the album art viewer's image is from: "itunes" for a candidate
    // from the iTunes artwork search, "embedded" for art the track's file
    // holds, "folder" for an image beside the music.
    readonly property string albumArtSourceKind: !root.albumArtViewerShowsCurrentTrack
        ? "itunes"
        : ((root.albumArtViewerFileInfo || ({})).embeddedCover === true ? "embedded" : "folder")
    // Save the listener's choice. Mono temporarily shows the spectrogram
    // without replacing that choice, even across a layout save.
    property int visualizationMode: 0
    // At a gapless handover the new path can arrive before its metadata.
    // Keep the ordered pair until the new layout is known or the queue clears.
    readonly property var reportedLayout: {
        if (!root.uiBridge.currentTrackPath)
            return { count: 0, labels: [] }
        const count = root.uiBridge.currentTrackChannels
        return count > 0 ? { count, labels: root.uiBridge.currentTrackChannelLabels || [] } : null
    }
    property var channelLayout: ({ count: 0, labels: [] })
    onReportedLayoutChanged: {
        if (root.reportedLayout !== null)
            root.channelLayout = root.reportedLayout
    }
    readonly property int channelCount: root.channelLayout.count
    readonly property bool pairAvailable: root.channelCount >= 2
    readonly property int shownMode: root.visualizationMode >= 2 && !root.pairAvailable
        ? 0 : root.visualizationMode
    property var selectedPair: []
    readonly property var channels: {
        const labels = root.channelLayout.labels
        if (root.selectedPair.length === 2 && root.selectedPair[0] < root.channelCount
                && root.selectedPair[1] < root.channelCount)
            return root.selectedPair
        const l = labels.indexOf("L")
        const r = labels.indexOf("R")
        return labels.length === root.channelCount && l >= 0 && r >= 0 ? [l, r] : [0, 1]
    }
    function chooseChannel(side, channel) {
        const pair = root.channels.slice()
        if (pair[1 - side] === channel)
            pair[1 - side] = pair[side]
        pair[side] = channel
        root.selectedPair = pair
    }
    // The last spectral plot stays live beneath the waveform.
    property int lastSpectrum: 0
    onVisualizationModeChanged: {
        if (root.visualizationMode !== 1)
            root.lastSpectrum = root.visualizationMode
    }
    readonly property int spectralMode: root.pairAvailable
        ? (root.shownMode === 1 ? root.lastSpectrum : root.shownMode) : 0
    readonly property int spectralTag: root.spectralMode < 2 ? 0
        : root.spectralMode | (root.channels[0] << 8) | (root.channels[1] << 16)
    onSpectralTagChanged: root.uiBridge.setSpectralPlot(root.spectralTag)

    function setVisualizationMode(mode) {
        if (mode >= 0 && (mode < 2 || (root.pairAvailable && mode <= 3)))
            root.visualizationMode = mode
    }

    function closeAlbumArtViewer() {
        if (root.albumArtPreviewActive) {
            root.endAlbumArtPreview(false)
            root.albumArtPreviewClosed()
            return
        }
        root.closeAlbumArtViewerNow()
    }

    // Closes the album art viewer, whether or not it shows a preview.
    function closeAlbumArtViewerNow() {
        root.albumArtViewerOpen = false
        root.albumArtShowsAppliedCover = false
        root.comparisonModeAvailable = false
        root.comparisonCurrentSource = ""
        root.comparisonCurrentInfoSource = ""
        root.comparisonCandidateSource = ""
        root.comparisonCandidateInfoSource = ""
        root.comparisonLabel = ""
    }

    function closeSpectrogramViewer() {
        root.spectrogramViewerOpen = false
    }

    function openSpectrogramViewer() {
        root.spectrogramViewerOpen = true
    }

    // Opens the visualization viewer in place of the album art viewer, or
    // closes it.
    function toggleSpectrogramViewer() {
        if (root.spectrogramViewerOpen) {
            root.closeSpectrogramViewer()
            return
        }
        if (root.albumArtViewerOpen) {
            root.closeAlbumArtViewer()
        }
        root.openSpectrogramViewer()
    }

    function toggleAlbumArtViewer() {
        if (root.albumArtViewerOpen) {
            root.closeAlbumArtViewer()
            return
        }
        if ((root.uiBridge.currentTrackCoverPath || "").length === 0) {
            return
        }
        if (root.spectrogramViewerOpen) {
            root.closeSpectrogramViewer()
        }
        root.openAlbumArtViewer()
    }

    function refreshAlbumArtFileInfo() {
        const infoSource = root.albumArtViewerInfoSource || ""
        if (infoSource.length <= 0) {
            root.albumArtViewerFileInfo = ({})
            return
        }
        root.uiBridge.requestImageFileDetails(root.albumArtViewerSource)
        root.albumArtViewerFileInfo = root.uiBridge.cachedImageFileDetails(root.albumArtViewerSource) || ({})
    }

    function openAlbumArtViewer() {
        if (!root.uiBridge.currentTrackCoverPath || root.uiBridge.currentTrackCoverPath.length === 0) {
            return
        }
        root.albumArtViewerSource = root.uiBridge.currentTrackCoverPath || ""
        root.albumArtViewerInfoSource = PathUtils.pathFromAnyUrl(root.albumArtViewerSource)
        root.albumArtViewerShowsCurrentTrack = true
        root.albumArtShowsAppliedCover = false
        root.albumArtInfoVisible = false
        root.albumArtViewResetToken += 1
        root.albumArtViewerFileInfo = ({})
        root.comparisonModeAvailable = false
        root.comparisonLabel = ""
        root.albumArtViewerOpen = true
    }

    function beginAlbumArtPreview() {
        if (!root.albumArtPreviewActive) {
            root.albumArtOpenBeforePreview = root.albumArtViewerOpen
            root.albumArtInfoVisibleBeforePreview = root.albumArtInfoVisible
        }
        root.albumArtPreviewActive = true
    }

    // Ends a preview from Replace from iTunes. After Apply to the playing
    // album, the viewer shows its art, which becomes the applied cover once
    // the album has it. After Apply to an album playback has moved on from,
    // it shows `appliedSource`, the applied image, until the track changes.
    // Otherwise it shows what it showed before the preview.
    function endAlbumArtPreview(applied, appliedSource) {
        if (!root.albumArtPreviewActive) {
            return
        }
        const coverSource = root.uiBridge.currentTrackCoverPath || ""
        if (!applied && (!root.albumArtOpenBeforePreview || coverSource.length === 0)) {
            // The viewer closes while it still shows the preview, and ends
            // it after: it fades out as it was, as it does with its art (the
            // preview ended first, and the viewer's heading, Show Current
            // Album Art and footer went on the fade's first frame).
            root.closeAlbumArtViewerNow()
            root.albumArtPreviewActive = false
            return
        }
        root.albumArtPreviewActive = false
        const showsApplied = applied && (appliedSource || "").length > 0
        root.albumArtViewerSource = showsApplied ? appliedSource : coverSource
        root.albumArtViewerInfoSource = PathUtils.pathFromAnyUrl(root.albumArtViewerSource)
        root.albumArtViewerShowsCurrentTrack = !showsApplied
        root.albumArtShowsAppliedCover = showsApplied
        root.albumArtAppliedDuringPlay = showsApplied ? root.currentPlaySerial() : 0
        root.comparisonModeAvailable = false
        root.comparisonCurrentSource = ""
        root.comparisonCurrentInfoSource = ""
        root.comparisonCandidateSource = ""
        root.comparisonCandidateInfoSource = ""
        root.comparisonLabel = ""
        root.albumArtInfoVisible = applied ? root.albumArtInfoVisible : root.albumArtInfoVisibleBeforePreview
        root.albumArtViewResetToken += 1
        if (root.albumArtInfoVisible) {
            root.refreshAlbumArtFileInfo()
        } else {
            root.albumArtViewerFileInfo = ({})
        }
        root.albumArtViewerOpen = true
    }

    // Previews from Replace from iTunes: the current art, or a candidate to
    // compare with it. The current art is the art of the album the search
    // was for, `currentSource`, which the dialog keeps once playback has
    // moved on. Whether the preview opened.
    function previewCurrentArt(currentSource) {
        if ((currentSource || "").length === 0) {
            return false
        }
        root.beginAlbumArtPreview()
        root.showCurrentArt(currentSource)
        return true
    }

    function previewSuggestion(rowMap, currentSource) {
        if (((rowMap && (rowMap.normalizedUrl || rowMap.previewSource || "")) || "").length === 0) {
            return false
        }
        root.beginAlbumArtPreview()
        root.showSuggestion(rowMap, currentSource || "")
        return true
    }

    function openAlbumArtViewerForCurrentArt() {
        root.showCurrentArt(root.uiBridge.currentTrackCoverPath || "")
    }

    function showCurrentArt(currentSource) {
        if (currentSource.length === 0) {
            return
        }
        root.albumArtShowsAppliedCover = false
        root.albumArtViewerSource = currentSource
        root.albumArtViewerInfoSource = PathUtils.pathFromAnyUrl(currentSource)
        root.albumArtViewerShowsCurrentTrack = true
        root.comparisonCurrentSource = currentSource
        root.comparisonCurrentInfoSource = root.albumArtViewerInfoSource
        root.comparisonCandidateSource = ""
        root.comparisonCandidateInfoSource = ""
        root.comparisonModeAvailable = false
        root.comparisonLabel = I18n.i18nc("@title the album's own art, shown in a preview", "Current Album Art")
        root.albumArtInfoVisible = true
        root.albumArtViewResetToken += 1
        root.refreshAlbumArtFileInfo()
        root.albumArtViewerOpen = true
    }

    // A candidate, which can be compared with the current art.
    function openAlbumArtViewerForSuggestion(rowMap) {
        root.showSuggestion(rowMap, root.uiBridge.currentTrackCoverPath || "")
    }

    function showSuggestion(rowMap, currentSource) {
        const previewSource = (rowMap && (rowMap.normalizedUrl || rowMap.previewSource || "")) || ""
        if (previewSource.length === 0) {
            return
        }
        root.albumArtShowsAppliedCover = false
        root.albumArtViewerSource = previewSource
        root.albumArtViewerInfoSource = (rowMap && (rowMap.normalizedPath || ""))
            || PathUtils.pathFromAnyUrl(previewSource)
        root.albumArtViewerShowsCurrentTrack = false

        root.comparisonCandidateSource = previewSource
        root.comparisonCandidateInfoSource = root.albumArtViewerInfoSource
        root.comparisonCurrentSource = currentSource
        root.comparisonCurrentInfoSource = PathUtils.pathFromAnyUrl(currentSource)
        root.comparisonModeAvailable = currentSource.length > 0
        root.comparisonLabel = I18n.i18nc("@title artwork found on iTunes, shown in a preview", "iTunes Artwork")

        root.albumArtInfoVisible = true
        root.albumArtViewResetToken += 1
        root.refreshAlbumArtFileInfo()
        root.albumArtViewerOpen = true
    }

    function switchComparisonImage() {
        if (!root.comparisonModeAvailable) {
            return
        }
        if (root.albumArtViewerShowsCurrentTrack) {
            root.albumArtViewerSource = root.comparisonCandidateSource
            root.albumArtViewerInfoSource = root.comparisonCandidateInfoSource
            root.albumArtViewerShowsCurrentTrack = false
            root.comparisonLabel = I18n.i18nc("@title artwork found on iTunes, shown in a preview", "iTunes Artwork")
        } else {
            root.albumArtViewerSource = root.comparisonCurrentSource
            root.albumArtViewerInfoSource = root.comparisonCurrentInfoSource
            root.albumArtViewerShowsCurrentTrack = true
            root.comparisonLabel = I18n.i18nc("@title the album's own art, shown in a preview", "Current Album Art")
        }
        root.albumArtInfoVisible = true
        root.albumArtViewResetToken += 1
        root.refreshAlbumArtFileInfo()
    }

    // Shows or hides the image's details; not during a preview, whose
    // details hold its Apply and Back to Results.
    function toggleAlbumArtInfoVisible(focusFullscreen) {
        if (!root.albumArtViewerOpen || root.albumArtPreviewActive) {
            return
        }
        if (!root.albumArtInfoVisible) {
            root.refreshAlbumArtFileInfo()
        }
        root.albumArtInfoVisible = !root.albumArtInfoVisible
        if (focusFullscreen) {
            focusFullscreen()
        }
    }

    function currentTrackItunesArtworkDisabledReason() {
        if ((root.uiBridge.currentTrackPath || "").trim().length === 0) {
            return I18n.i18nc("@info why iTunes artwork cannot be searched", "No active track.")
        }
        if ((root.uiBridge.currentTrackAlbum || "").trim().length === 0) {
            return I18n.i18nc("@info why iTunes artwork cannot be searched", "Album metadata is missing.")
        }
        if ((root.uiBridge.currentTrackArtist || "").trim().length === 0) {
            return I18n.i18nc("@info why iTunes artwork cannot be searched", "Artist metadata is missing.")
        }
        return ""
    }

    // The dialog opens over the window the viewer is in, which it follows
    // itself.
    function openItunesArtworkDialog(dialog) {
        // From the viewer's menu during a preview: a new search, over what
        // the viewer showed before the preview.
        root.endAlbumArtPreview(false)
        Qt.callLater(function() {
            root.uiBridge.searchCurrentTrackArtworkSuggestions()
            dialog.open()
        })
    }

    function currentPlaySerial() {
        return Number(root.uiBridge.currentPlaySerial || 0)
    }

    function handleSnapshotChanged() {
        // An applied cover shows until the next play starts; then the viewer
        // follows playback again.
        if (root.albumArtShowsAppliedCover
                && root.currentPlaySerial() !== root.albumArtAppliedDuringPlay) {
            root.albumArtShowsAppliedCover = false
            root.albumArtViewerShowsCurrentTrack = true
        }
        // A preview's current art is the searched album's, also once
        // playback has moved on.
        if (root.albumArtViewerOpen
                && !root.albumArtPreviewActive
                && root.albumArtViewerShowsCurrentTrack
                && root.albumArtViewerSource !== (root.uiBridge.currentTrackCoverPath || "")) {
            root.albumArtViewerSource = root.uiBridge.currentTrackCoverPath || ""
            root.albumArtViewerInfoSource = PathUtils.pathFromAnyUrl(root.albumArtViewerSource)
            if (root.comparisonModeAvailable || root.comparisonCurrentSource.length > 0) {
                root.comparisonCurrentSource = root.albumArtViewerSource
                root.comparisonCurrentInfoSource = root.albumArtViewerInfoSource
            }
            if (root.albumArtInfoVisible) {
                root.refreshAlbumArtFileInfo()
            } else {
                root.albumArtViewerFileInfo = ({})
            }
        } else if (root.albumArtViewerOpen
                && root.albumArtViewerInfoSource
                    !== PathUtils.pathFromAnyUrl(root.albumArtViewerSource || "")) {
            root.albumArtViewerInfoSource = PathUtils.pathFromAnyUrl(root.albumArtViewerSource || "")
            if (root.albumArtInfoVisible) {
                root.refreshAlbumArtFileInfo()
            } else {
                root.albumArtViewerFileInfo = ({})
            }
        }
    }

    property var bridgeConnection: Connections {
        target: root.uiBridge

        // A new play, which may be of the same file and so change neither
        // the track's path nor its art.
        function onTrackIdentityChanged() {
            if (root.albumArtShowsAppliedCover) {
                root.handleSnapshotChanged()
            }
        }

        function onImageFileDetailsChanged(path) {
            const infoSource = root.albumArtViewerInfoSource || ""
            if (!root.albumArtViewerOpen || infoSource.length <= 0 || path !== infoSource) {
                return
            }
            root.albumArtViewerFileInfo = root.uiBridge.cachedImageFileDetails(root.albumArtViewerSource) || ({})
        }
    }
}
