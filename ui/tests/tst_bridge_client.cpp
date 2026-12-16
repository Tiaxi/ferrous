// SPDX-License-Identifier: GPL-3.0-or-later

#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaProperty>
#include <QMutex>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QSemaphore>
#include <QThreadPool>
#include <QSocketNotifier>
#include <QFutureWatcher>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>
#include <QTemporaryDir>
#include <QUrl>
#include <QClipboard>
#include <QGuiApplication>
#include <QtTest/QtTest>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#define private public
#include "../src/BridgeClient.h"
#include "../src/ConsoleTee.h"
#include "../src/DiagnosticsLog.h"
#include "../src/MprisController.h"
#include "../src/TagEditorController.h"
#include "../src/CoverImageProvider.h"
#include "../src/ItunesPreviewImageProvider.h"
#include "../src/QmlNetworkAccess.h"
#include "../src/CoverRevisionLinks.h"
#include "../src/GlobalSearchResultsModel.h"
#include "../src/MprisController.h"
#include "../src/SpectrogramItem.h"
#include "../src/WindowPresence.h"
#include "../src/DiagnosticsLogView.h"
#undef private

#include "../src/FerrousBridgeFfi.h"
#include "../src/Localization.h"
#include "../src/TrackPath.h"
#include "../src/QmlTypes.h"
#include "../src/BinaryBridgeCodec.h"
#include <QtEndian>
#include "../src/SpectrogramTraceLogging.h"
#include "FlacFixture.h"
#include "TestBridgeStart.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "TestUserDirectories.h"

namespace {

// Let `client`, isolated from the bridge, take commands as if it sent them.
void acceptCommands(BridgeClient &client) {
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
}

void isolateBridgeClient(BridgeClient &client) {
    // Settle the constructor's queued activity update before disconnecting.
    client.updateSpectrogramActivity();
    client.m_bridgePollTimer.stop();
    if (client.m_bridgeWakeNotifier != nullptr) {
        client.m_bridgeWakeNotifier->setEnabled(false);
        delete client.m_bridgeWakeNotifier;
        client.m_bridgeWakeNotifier = nullptr;
    }
    client.m_bridgeWakeFd = -1;
    client.shutdownBridgeGracefully();
    if (client.m_ffiBridge != nullptr) {
        ferrous_ffi_bridge_destroy(client.m_ffiBridge);
        client.m_ffiBridge = nullptr;
    }
    client.m_connected = false;
}

QByteArray makePrecomputedFrame(
    const int bins,
    const int channelCount,
    const int columns,
    const int startIndex,
    const int totalEstimate,
    const quint64 trackToken,
    const quint64 generation,
    const quint32 widgetWidth = 0,
    const quint32 hopSize = 1024,
    const quint32 sampleRate = 48000,
    const quint32 fftSize = 0,
    const quint64 trackFrames = 0,
    const quint32 endColumn = 0,
    const bool placedByColumn = false,
    const bool bufferReset = true,
    const quint64 replacesToken = 0) {
    constexpr int headerLen = 78;
    QByteArray raw(headerLen + bins * channelCount * columns, '\0');
    auto *d = reinterpret_cast<quint8 *>(raw.data());

    const quint32 payloadLen = static_cast<quint32>(raw.size() - 4);
    memcpy(d, &payloadLen, sizeof(payloadLen));
    const int base = 4;
    d[base] = 0xA2;
    memcpy(d + base + 1, &trackToken, sizeof(trackToken));
    memcpy(d + base + 9, &generation, sizeof(generation));
    const quint16 encodedBins = static_cast<quint16>(bins);
    const quint16 encodedColumns = static_cast<quint16>(columns);
    memcpy(d + base + 17, &encodedBins, sizeof(encodedBins));
    memcpy(d + base + 19, &encodedColumns, sizeof(encodedColumns));
    d[base + 21] = static_cast<quint8>(channelCount);
    const quint32 encodedStart = static_cast<quint32>(startIndex);
    const quint32 encodedTotal = static_cast<quint32>(totalEstimate);
    const float coverage = 1.0f;
    memcpy(d + base + 22, &encodedStart, sizeof(encodedStart));
    memcpy(d + base + 26, &encodedTotal, sizeof(encodedTotal));
    memcpy(d + base + 30, &sampleRate, sizeof(sampleRate));
    memcpy(d + base + 34, &hopSize, sizeof(hopSize));
    memcpy(d + base + 38, &coverage, sizeof(coverage));
    d[base + 43] = bufferReset ? 1 : 0;
    memcpy(d + base + 45, &widgetWidth, sizeof(widgetWidth));
    memcpy(d + base + 49, &fftSize, sizeof(fftSize));
    memcpy(d + base + 53, &trackFrames, sizeof(trackFrames));
    memcpy(d + base + 61, &endColumn, sizeof(endColumn));
    d[base + 65] = placedByColumn ? 1 : 0;
    memcpy(d + base + 66, &replacesToken, sizeof(replacesToken));

    for (int col = 0; col < columns; ++col) {
        for (int ch = 0; ch < channelCount; ++ch) {
            for (int bin = 0; bin < bins; ++bin) {
                const int offset = headerLen + col * channelCount * bins + ch * bins + bin;
                raw[offset] = static_cast<char>(ch == 0 ? 0x11 : 0x77);
            }
        }
    }
    return raw;
}

// Whether `fd` would wake the client's notifier now.
bool wakeFdIsReadable(int fd, int timeoutMs = 0) {
    pollfd target{fd, POLLIN, 0};
    return ::poll(&target, 1, timeoutMs) > 0 && (target.revents & POLLIN) != 0;
}

// A command the backend does not know, which it answers with an error event.
constexpr quint16 kUnknownCommandId = 0xFFFF;

bool sendUnknownCommand(FerrousFfiBridge *bridge) {
    const QByteArray command = BinaryBridgeCodec::encodeCommandNoPayload(kUnknownCommandId);
    return ferrous_ffi_bridge_send_binary(
        bridge,
        reinterpret_cast<const std::uint8_t *>(command.constData()),
        static_cast<std::size_t>(command.size()));
}

int unknownCommandErrors(const QSignalSpy &errors) {
    const QString expected = QStringLiteral("unknown binary command id %1").arg(kUnknownCommandId);
    return static_cast<int>(std::count_if(errors.cbegin(), errors.cend(),
        [&expected](const QList<QVariant> &error) { return error.at(0).toString() == expected; }));
}

using flac_fixture::flacWithComments;

// A snapshot of `path` playing at `seconds`, as the engine read it now.
BinaryBridgeCodec::DecodedSnapshot playbackSnapshot(
    const QString &path, double seconds, quint64 trackToken) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = path;
    snapshot.playback.positionSeconds = seconds;
    snapshot.playback.durationSeconds = 180.0;
    snapshot.playback.trackToken = trackToken;
    snapshot.playback.positionSampledAtNs = monotonicNowNs();
    snapshot.playback.positionAdvancing = true;
    return snapshot;
}

// Where the client's playback clock is now.
double clockPosition(const BridgeClient &client) {
    const PlaybackClock *clock = client.playbackClock();
    return clock->positionAt(clock->nowNs());
}

// Show `item` the data of track `token` from its start, as the worker does.
void feedTrackData(SpectrogramItem &item, quint64 token) {
    constexpr int bins = 8;
    item.feedPrecomputedChunk(
        QByteArray(), bins, 0, 0, 0, 8192, 48000, 1024, false, true, token, true);
    item.feedPrecomputedChunk(
        QByteArray(64 * bins, '\x40'), bins, 0, 64, 0, 8192, 48000, 1024, false, false, token,
        false);
}

} // namespace


class BridgeClientTest : public QObject {
    Q_OBJECT

public:
    // Each test's user directories are made in `userDirectoriesParent`.
    explicit BridgeClientTest(QString userDirectoriesParent)
        : m_userDirectoriesParent(std::move(userDirectoriesParent)) {}

private slots:
    void init();
    void cleanup();
    void aQueryOverItsTimeIsStoppedWithoutAWarning();
    void gstreamerKeepsItsRegistryOutOfTheTestsDirectories();
    void libraryViewStateKeepsOffsetsIntoTallRows();
    void savedWindowGeometryIsFittedToTheScreens();
    void windowLayoutIsSentAsTheBackendReadsIt();
    void savedWindowLayoutIsDecodedAndFittedToTheScreens();
    void queueColumnWidthsAreSentAsTheBackendReadsThem();
    void volumeShowsTheRequestUntilTheBackendHasTakenIt();
    void queueColumnWidthsAreDecodedFromTheSettingsAndTheWindowLayout();
    void settingsAreSentAndDecodedAsTheBackendHasThem_data();
    void settingsAreSentAndDecodedAsTheBackendHasThem();
    void audioOutputPreferenceAndDevicesReachTheDialog();
    void replayGainSettingsAreSentAndDecodedAsTheBackendHasThem();
    void lastFmNowPlayingShortTracksIsSentAndEndsTheSettingsSection();
    void lastFmSendScrobblesAtPlayEndIsSentAndEndsTheSettingsSection();
    void videoSoundtrackUsesTheCurrentPlayToken();
    void appliedReplayGainIsShownForTheCurrentTrackOnly();
    void lastFmScrobbleIndicatorIsDecodedAsTheBackendSendsIt();
    void lastFmScrobbleIndicatorFollowsSnapshotsAndPausingIsSent();
    void lastFmStatusIsDecodedAsTheBackendSendsIt();
    void lastFmStatusIsWordedForEachKind();
    void lastFmQueueFileProblemsAreWordedBeforeTheStatus();
    void queueColumnWidthsKeepTheNewestWhileAcksAreLate();
    void keyboardShortcutsAreSentAsTheBackendReadsThem();
    void keyboardShortcutsAreDecodedFromTheSettingsWithinTheirBounds();
    void keyboardShortcutsKeepTheNewestWhileAcksAreLate();
    void spectrogramActivityFollowsVisibleItemsAndWindows();
    void spectralPlotRejectsOtherPairs();
    void spectrogramViewAnchorsReachTheBackend();
    void spectrogramActivityStopsForAWindowOffScreen();
    void spectrogramPanesOnScreenKeepTheirHistoryWhileAnotherWindowIsAway();
    void spectrogramTrackChangeWhileNoPaneIsShownAllocatesNoRings_data();
    void spectrogramTrackChangeWhileNoPaneIsShownAllocatesNoRings();
    void spectrogramSessionsBeforeAStopNeverFillReleasedPanes();
    void spectrogramStopsCountedByTheBackendMatchTheClient();
    void spectrogramColumnsOfAClearedTrackAreDropped();
    void tagJobsKeepUiResponsiveAndDiscardClosedLoads();
    void tagEditorAsyncFileRoundTrip();
    void tagEditorLoadsAlbumDiscs_data();
    void tagEditorLoadsAlbumDiscs();
    void tagEditorKeepsConflictsAndSavesTheOtherFileAgain();
    void tagEditorRenamesThroughTheBridgeGate();
    void tagEditorRenameReachesTheBridgeQueue();
    void tagEditorSaveSendsOnlyChangedFields();
    void tagEditorSavesFullDateRowAndKeepsOtherTags();
    void tagEditorShowsRefusedEditsAndKeepsTheFile();
    void tagEditorLoadReportsUnreadableFiles();
    void tagEditorAutoNumberRestartsInEachFolder();
    void tagEditorReportsFailuresAsAProperty();
    void tagEditorPutsACauseCodeInWords_data();
    void tagEditorPutsACauseCodeInWords();
    void tagEditorShowsTheCauseOfARealFailure_data();
    void tagEditorShowsTheCauseOfARealFailure();
    void tagEditorKeepsExtraValuesUntilTheirFieldIsSaved();
    void tagEditorSelectionIsAModelRole();
    void tagEditorTellsWhetherARowHasAnError();
    void tagEditorTellsWhetherARowsRenameFailed();
    void tagEditorEditsOfManyRowsAnnounceOnce();
    void tagEditorTellsMixedValuesApartFromText();
    void tagEditorRenameKeepsRowsInPlace();
    void tagEditorExitDoesNotWaitForAStalledSave();
    void bridgeProtocolMatchesRust();
    void batchRemovalCodecPreservesIndices();
    void pathListsFarBeyond64KiBAreSentWholeInOneCommand();
    void thousandsOfAppendedPathsReachTheBackendInOrder();
    void saveQueueAsPlaylistRoundTripsWithoutChangingTheQueue();
    void queueUndoSectionIsDecoded();
    void undoSendsTheOfferedChangeAndSelectsTheRestoredRowsOnce();
    void redoSendsTheOfferedRedoAndFollowsItsKind();
    void aClearedQueueComesBackAndGoesAgainThroughTheBackend();
    void removedAndReplacedRowsComeBackThroughTheBackend();
    void aClearedQueueSelectionStaysClearedAsRowsAreInserted();
    void playNextSectionIsDecoded();
    void queueSearchSectionIsDecoded();
    void queueSearchTakesOnlyResultsOfItsQueryForTheRowsShown();
    void findInQueueFindsAndPlaysRowsThroughTheBackend();
    void playNextMarksNumberTheRowsOfTheirRevision();
    void marksComeBackWithAnUndoneRemovalThroughTheBackend();
    void tagEditorPreviewsRenamesWithoutRenaming();
    void aRenamePreviewOfRowsLoadedAgainIsOutOfDate();
    void anUndoOfAClearWhileStoppedKeepsTheStoppedRowOfARepeatedTrack();
    void movedRowsGoBackThroughTheBackendAndAreSelected();
    void artworkGoesToTheTrackItWasSearchedForAfterPlaybackMovesOn();
    void aFailedArtworkSearchSaysSoApartFromFindingNothing();
    void artworkSearchAndApplyUseTheSameNativeTrack();
    void artworkChecksTheSearchTargetBeforeReplacingTheCover_data();
    void artworkChecksTheSearchTargetBeforeReplacingTheCover();
    void aConfirmedRenameRunsOnlyThePreviewedRenames();
    void aConfirmedRenameChecksThePreviewedSources_data();
    void aConfirmedRenameChecksThePreviewedSources();
    void commandsOverTheBoundAreRefusedVisibly();
    void stringsPastTheOldLengthLimitCrossWhole();
    void playAtDoesNotEmitImmediateSnapshotChanged();
    void playAtKeepsTheClockUntilTheEngineSwitches();
    void trackSwitchReanchorsBeforeSpectrogramData_data();
    void trackSwitchReanchorsBeforeSpectrogramData();
    void sameFileReplayReanchorsByTrackToken_data();
    void sameFileReplayReanchorsByTrackToken();
    void playSerialFollowsTheBridge();
    void stopAfterCurrentNamesThePlayAndFollowsTheEngine();
    void noOpNextPreservesPosition();
    void playWhilePlayingSendsOnePlayCommandAndNoError();
    void queueSnapshotKeepsRawCoverPathsInRows();
    void queueTotalReadsAsAClockTime();
    void queuePathFallbackUsesCachedFirstIndex();
    void queueDeltasChangeOnlyTheirRowsWithoutAReset();
    void queueCountAndTotalsAreToldInThePollThatChangesTheRows();
    void playingRowIsToldInThePollThatChangesTheRows();
    void whatPlaysIsToldWithThePlayingRow();
    void firstPlayTellsWhatPlaysWithThePlayingRowThroughTheBackend();
    void queueRowRangeMovesDecodeAndMoveTheirRowsOnce();
    void movedQueueRowsTravelAsOneCommandWithTheRustLayout();
    void libraryItemsTravelAsOneCommandWithTheRustLayout();
    void aMissedQueueRevisionAsksForTheWholeQueueOnce();
    void rowCommandsCarryTheQueueRevision();
    void aLargeQueueEditDecodesOnlyTheChangedRows();
    void gaplessAndRepeatOneMoveOnlyThePlayingRow();
    void aPlayingIndexFromBeforeAnEditMarksOnlyTheCurrentTracksRow();
    void playingQueueLengthFollowsTheCurrentRow();
    void snapshotWorkerDecodesPacketsInTheirOrder();
    void snapshotWorkerDropsPacketsOfAnEarlierGeneration();
    void droppedQueueRowsAreFreedOnTheWorker();
    void largeSnapshotsApplyFromTheWorkerInOrder();
    void libraryTreesWaitForTheWorkerSnapshotsBeforeThem();
    void libraryTreesBehindWorkerSnapshotsDoNotSpinTheWakeUp();
    void realBridgeQueueEditsArriveAsRowSignals();
    void aSelectionFollowsAQueueChangeMadeBeforeItsEcho();
    void aRestoredRowSelectedOnUndoStaysSelected();
    void aSelectionStandsUntilItsEcho();
    void aSelectionStandsOverASectionTheRowsCannotTake();
    void aSelectionTheBackendNeverGotHoldsNothing();
    void playingARowHoldsNoSelection();
    void selectionSerialIsDecodedAndSentAsTheBackendReadsIt();
    void inProcessBridgeInstallsWakeNotifier();
    void aStalledClientReceivesTheLatestQueueAndEveryError();
    void aDrainEndsWithNoWakeupPending();
    void scheduleBridgePollDisablesWakeNotifierAndPrefersSoonerRearm();
    void bridgePollRunResultCountsPrecomputedSpectrogramWork();
    void precomputedSpectrogramChunksRouteDirectlyToRegisteredItems();
    void spectrogramPanesSizeTheirRingsForTheWidthTheSessionDecodesFor();
    void spectrogramFramesCarryTheTracksFrames();
    void spectrogramResetFramesSayHowTheirColumnsArePlaced();
    void spectrogramHandOverFramesGiveTheColumnsToTheNewPlay();
    void cappedSpectrogramFramesShrinkEachPanesRingColumns();
    void spectrogramFramesCarryHopsOfMoreThanSixteenBits();
    void delayedSpectrogramBatchesPreserveColumnsAndRejectOldGeneration();
    void spectrogramDetailedTraceLoggingRequiresExplicitOptIn();
    void diagnosticsWritesBatchOffHotPath();
    void profileDiagnosticsBypassUiThreadDiskQueue();
    void clearDiagnosticsDropsPendingDiskWrites();
    void reportedErrorsAreLoggedWithTheirCategoryAndSeverity();
    void scrubCommandsStayWithTheirGestureAndLeaveTheSeekSerialAlone();
    void pendingSeekIgnoresStalePlaybackSnapshotUntilTargetArrives();
    void seekThatDoesNotLandReleasesThePlayhead();
    void seekLandingElsewhereReanchorsThePlayhead();
    void seekPublishesOptimisticPositionAndExtendsPendingWindow();
    void seekImmediatelyReanchorsRegisteredCenteredSpectrograms();
    void stopSnapshotReanchorsCenteredSpectrogramsToBeginning();
    void stopSnapshotLeavesRollingSpectrogramsParked();
    void stopSnapshotClearsPendingSeekWindow();
    void aCenteredRingShowingTheWholeTrackSurvivesStopAndPlay();
    void asyncImageFileDetailsRequestCachesAndSignals();
    void asyncImageFileDetailsAcceptsImageProviderUrl();
    void imageFileDetailsTellEmbeddedCoversFromFolderImages();
    void itunesArtworkUrlRequestsLargestRendition_data();
    void itunesArtworkUrlRequestsLargestRendition();
    void itunesArtworkUrlRejectsUnexpectedSources_data();
    void itunesArtworkUrlRejectsUnexpectedSources();
    void itunesArtworkFoundTextIsPlainWords();
    void itunesSearchFailuresAtAProxyArePlainWords();
    void itunesRectangularArtworkRowUsesNormalizedFileDetails();
    void testMutedChannelsMaskDecoding();
    void currentTrackChannelsExposesDecodedMetadata();
    void mutedChannelsKeepEveryBitOfTheMask();
    void channelsAreSilentWhenMutedOrLeftOutBySolos();
    void soloedChannelsKeepEveryBitOfTheMask();
    void metadataChannelLabelsDecodeOptionalTail();
    void channelLayoutFollowsMatchingMetadataAcrossTracks();
    void metadataTreeKeysDecodeAfterTheChannelLabels();
    void currentTrackTreeKeysFollowTheMetadataOfTheCurrentTrack();
    void metadataTrackTotalDecodesAfterTheTreeKeys();
    void currentTrackLibraryPathFollowsTheMetadataOfTheCurrentTrack();
    void currentTrackTotalBelongsToTheCurrentTracksNumber();
    void currentTrackCoverNamedFollowsTheMetadataCover();
    void itunesSquareArtworkReuseSkipsRedundantNormalization();
    void itunesArtworkPreviewUrlIsCheckedAsTheFullSizeOne_data();
    void itunesArtworkPreviewUrlIsCheckedAsTheFullSizeOne();
    void itunesPreviewStoreAnswersEachWaiterOnce();
    void itunesPreviewsComeFromTheAppAndTheEngineFetchesNothing();
    void aStaleOrOversizedItunesPreviewShowsNothing();
    void trackOnlySnapshotSetsTrackFlagOnly();
    void gaplessHandoffSetsIdentityFlagBeforeMetadata();
    void trackCoverIsTheBackendsChoiceWithItsStamp();
    void trackCoverHasNoFallbackOfTheUisOwn();
    void trackCoverStaysUntilTheNextTracksCoverIsKnown_data();
    void trackCoverStaysUntilTheNextTracksCoverIsKnown();
    void trackCoverWaitsForTheNextTracksLateMetadata_data();
    void trackCoverWaitsForTheNextTracksLateMetadata();
    void trackCoverStaysThroughRepeatOne();
    void trackCoverTakesTheQueueRowsCoverBeforeTheMetadata();
    void mprisRepublishesOnTrackChanges_data();
    void mprisRepublishesOnTrackChanges();
    void mprisDesktopEntryIsTheAppsDesktopEntry();
    void mprisPublishesPlaybackStateOnPlaybackSignal();
    void mprisCanPauseWhilePaused();
    void mprisControllerConstructionDoesNotCrash();
    void mprisArtUrlConvertsImageProviderToFileUrl();
    void mprisPublishesNewArtWhenTheCoverIsReplacedAtTheSamePath();
    void coverRevisionLinksAreMadeOncePerStampAndOldOnesRemoved();
    void coverRevisionLinksKeepThePublishedLinkThroughABurst();
    void mprisMetadataIsRebuiltOnlyForTrackChanges();
    void mprisAlbumArtistComesFromAlbumArtistTag();
    void trackWithoutTitleOrArtistTagsShowsItsFileName();
    void nextTrackHoldsTheTextBeforeUntilItsOwnIsKnown();
    void nextTrackWithoutTagsKeepsNoTextOfTheTrackBefore();
    void stoppingEndsTheWaitForTheTracksText();
    void clearingTheQueueWhileStoppedLeavesNoTrack();
    void trackTextComesFromTheCurrentTracksQueueRowOnly();
    void albumArtistFollowsMatchingMetadataAcrossTracks();
    void mprisPositionReadsThePlaybackClock();
    void mprisRateWritePausesOnlyForZero();
    void spectrogramModesReachTheViewsBeforeTheBackend_data();
    void spectrogramModesReachTheViewsBeforeTheBackend();
    void mprisOpenUriOpensOnlyLocalFiles();
    void eventsAreLoggedAsInfoLinesAndCopiedWithoutPaths();
    void loggingDoesNotWaitForAStalledDisk();
    void readingTheLogDoesNotWaitForAStalledDisk();
    void diagnosticsShowsAndCopiesLinesLoggedWhileItIsOpen();
    void diagnosticsKeepsTheConsoleAndTheAppInTheOrderTheyLogged();
    void mprisSeekedReportsEachSeekWhereItLanded();
    void mprisCannotSeekAStoppedTrack();
    void mprisReportsAReplayOfTheSameFileAsSeeked();
    void mprisExportsTheTrackBeforeWholeWhileTheTextIsHeld();
    void mprisSetPositionDuringTheHoldSeeksThePlayingTrack();
    void mprisHoldFollowsASecondTrackChangeAndEndsOnStop();
    void mprisHoldEndsForATrackWhoseTextReadsTheSame();
    void mprisExportsNoArtOfTheTrackBeforeAfterTheRowEndsTheHold();
    void mprisExportsNoArtOfTheTrackBeforeAfterAStopEndsTheHold();
    void playbackErrorPacketReachesBridgeError();
    void anErrorsSystemTextReachesBridgeErrorApart();
    void backendFailurePacketShowsStoppedState();
    void requestedStopIsNotABackendFailure();
    void commandsToAStoppedBackendFailWithoutRepeatingWhy();
    void aBackendThatCannotStartIsABackendFailure();
    void quittingSendsNothingToTheStoppedBackend();
    void eachTestStartsWithEmptyUserDirectories_data();
    void eachTestStartsWithEmptyUserDirectories();
    void destroyingTheClientWaitsForTheBackendsFinalSave();
    void settingDefaultsAreANewBackendsSettings();
    void theDynamicRangeKeepsTheBackendsWholeRange();
    void saveBeforeQuitReportsAFailedSaveAndSavesOnRetry();
    void saveBeforeQuitFailsWhenTheBackendHasStopped();
    void aFailedSaveBeforeQuitDecodesWhatAndWhy();
    void spectrogramOverlaySettingsApplyFromSnapshot();
    void analysisFrameTellsAFileThatEndsEarly();
    void analysisFrameOfAWholeEmptyOverviewDropsThePeaksBefore();
    void spectrogramOverlaySettingsDecodeFromBinaryPayload();
    void testSoloChannelCommandEncoding();
    void channelLevelCommandsCarryTheSourceToken();
    void testSoloedChannelsDecoding_data();
    void testSoloedChannelsDecoding();
    void testPlaybackTrackTokenDecoding();
    void testChannelButtonsVisibilityDecoding();
    void aLibraryTreeComesWithItsViewState();
    void theSavedLibraryViewComesWithTheFirstTree();
    void volumeTheBackendSendsReachesTheSliderAndMpris();
    void libraryChangesNotifyOnlyLibraryProperties();
    void libraryLoadedFollowsTheBackend();
    void testBinariesSetNoFileBrowserNameDetector();
    void detectedFileBrowserNameNotifiesOnlyWhenItChanges();
    void aDetectedFileBrowserNameIsNeverMarkup_data();
    void aDetectedFileBrowserNameIsNeverMarkup();
    void clientsFindTheFileBrowserNameWithTheDetectorSet();
    void libraryWatchingDecodesFromBinaryPayload();
    void libraryScanErrorsAreReportedAsLibraryErrors();
    void unwatchedLibraryRootsAreShownAndReportedOnce();
    void expectedUnwatchedLibraryRootsAreShownButNotReported();
    void searchExtendedMatchDetailsDecodeAndHighlight();
    void searchResultsRankFilterAndHighlight();
    void searchProtocolTotalsAndExpansion();
    void searchSuggestionAndMoreRowsArriveWithTheirResults();
    void searchRefreshAfterALibraryChangeKeepsTheQuerysState();
    void searchDeferredResultsRejectSupersededQuery();
    void searchTypedBackToTheQuerySentEndsItsSearch();
    void searchModelDelegateTypeValuesCorrect();
    void clearSearchQueryRetainsModelRows();
    void searchModelInsertsAFirstResultListAtOnce();
    void searchRetainAndReuseIntegration();
    void coverImageProviderLoadsValidImage();
    void coverImageProviderRespectsRequestedSize();
    void coverImageProviderNeverEnlargesACover();
    void coverImageProviderHandlesMissingFile();
    void coverImageProviderCancelDoesNotCrash();
    void coverImageProviderUrlForPathFormat();
    void coverImageProviderReadsTheFileOfAStampedId();
    void replacedCoverReloadsForANewStampButNotFromTheCache_data();
    void replacedCoverReloadsForANewStampButNotFromTheCache();
    void drawsOffscreenUnlessAPlatformIsChosen();
private:
    QString m_userDirectoriesParent;
    // The current test's own user directories; see init().
    std::optional<TestUserDirectories> m_userDirectories;
};

// Each test starts its bridges with empty user directories, so none restores
// the session, settings or library that an earlier test's bridge saved.
void BridgeClientTest::init() {
    m_userDirectories.emplace(m_userDirectoriesParent);
    QVERIFY(m_userDirectories->isValid());
}

// The test's bridges are destroyed by now.
void BridgeClientTest::cleanup() {
    m_userDirectories.reset();
}

namespace {

// A frame of `columns` columns for `channels` channels from track column
// `start`: a session's reset when `reset`, which clears the history.
QByteArray spectrogramFrame(
    int channels, int columns, int start, quint64 trackToken, quint64 generation, bool reset) {
    QByteArray frame = makePrecomputedFrame(16, channels, columns, start, 10'000, trackToken, generation);
    frame[47] = reset ? 1 : 0;
    frame[48] = reset ? 1 : 0;
    return frame;
}

QByteArray spectrogramActiveCommand(bool active) {
    return BinaryBridgeCodec::encodeCommandU8(BinaryBridgeCodec::CmdSetSpectrogramActive, active ? 1 : 0);
}

// What the backend publishes of its spectrogram deactivations, as the test
// lets them happen.
struct TestSpectrogramStops {
    quint64 count{0};
    quint64 generation{0};

    void attach(BridgeClient &client) {
        client.m_spectrogramStopsOverride = [this](quint64 &stops, quint64 &stopGeneration) {
            stops = count;
            stopGeneration = generation;
            return true;
        };
    }
};

// The track columns from `first` to `last` of a centered pane, or the ring
// sequences of a rolling one, all held.
bool ringHolds(const SpectrogramItem &pane, qint64 first, qint64 last, bool rolling) {
    for (qint64 index = first; index <= last; ++index) {
        if (pane.ringColumnLocked(index, rolling) == nullptr) {
            return false;
        }
    }
    return true;
}

} // namespace

void BridgeClientTest::spectrogramActivityFollowsVisibleItemsAndWindows() {
    BridgeClient client;
    isolateBridgeClient(client);
    QQuickWindow first;
    QQuickWindow second;
    QQuickItem parent(first.contentItem());
    SpectrogramItem embedded(&parent);
    SpectrogramItem viewer(second.contentItem());
    client.registerSpectrogramItem(&embedded, 0);
    client.registerSpectrogramItem(&viewer, 0);
    QTRY_VERIFY(!client.m_spectrogramActive);
    first.show();
    QTRY_VERIFY(client.m_spectrogramActive);
    parent.setVisible(false);
    QTRY_VERIFY(!client.m_spectrogramActive);
    second.show();
    QTRY_VERIFY(client.m_spectrogramActive);
    second.setVisibility(QWindow::Minimized);
    QTRY_VERIFY(!client.m_spectrogramActive);
    second.showNormal();
    QTRY_VERIFY(client.m_spectrogramActive);
    viewer.setVisible(false);
    QTRY_VERIFY(!client.m_spectrogramActive);
    parent.setVisible(true);
    QTRY_VERIFY(client.m_spectrogramActive);
    second.hide();
    embedded.setParentItem(second.contentItem());
    QTRY_VERIFY(!client.m_spectrogramActive);
    second.show();
    QTRY_VERIFY(client.m_spectrogramActive);
    client.unregisterSpectrogramItem(&embedded);
    QTRY_VERIFY(!client.m_spectrogramActive);
    client.registerSpectrogramItem(&embedded, 0);
    client.registerSpectrogramItem(&embedded, 1);
    QCOMPARE(client.m_spectrogramRoutes.size(), 2);
    QTRY_VERIFY(client.m_spectrogramActive);
    client.unregisterSpectrogramItem(&embedded);
    QTRY_VERIFY(!client.m_spectrogramActive);
    auto *temporary = new SpectrogramItem(second.contentItem());
    client.registerSpectrogramItem(temporary, 0);
    QTRY_VERIFY(client.m_spectrogramActive);
    delete temporary;
    QTRY_VERIFY(!client.m_spectrogramActive);
    const QByteArray activeCommand = BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramActive, 1);
    QCOMPARE(activeCommand, QByteArray::fromHex("40000100000001"));
}

// Where a centered view the user moved is reaches the analysis: once for
// the lanes that share it, the last of a drag's anchors always, and at once
// when the view follows the playhead again. The layout is the one
// view_anchor_command_decodes_its_track_and_anchor in
// src/frontend_bridge/ffi.rs reads.
void BridgeClientTest::spectralPlotRejectsOtherPairs() {
    BridgeClient client;
    isolateBridgeClient(client);
    QByteArray sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &command) {
        sent = command;
        return true;
    };
    SpectrogramItem item;
    item.setWidth(320);
    client.registerSpectrogramItem(&item, 0);
    constexpr quint32 pan = 2 | (5 << 8) | (1 << 16);
    client.setSpectralPlot(pan);
    QCOMPARE(sent.size(), 10);
    QCOMPARE(qFromLittleEndian<quint16>(sent.constData()), quint16(92));
    QCOMPARE(qFromLittleEndian<quint32>(sent.constData() + 6), pan);
    QByteArray raw = makePrecomputedFrame(SpectrogramItem::PairBytes, 1, 2, 0, 12, 42, 7);
    QVERIFY(!client.parsePrecomputedSpectrogramFrame(raw).valid);
    raw[4] = char(0xA3);
    raw.insert(78, QByteArray(4, char(0)));
    qToLittleEndian<quint32>(quint32(raw.size() - 4), raw.data());
    qToLittleEndian<quint32>(pan, raw.data() + 78);
    QVERIFY(client.parsePrecomputedSpectrogramFrame(raw).valid);
    QVERIFY(item.m_precomputedReady);
    client.setSpectralPlot(pan + 1);
    QVERIFY(!item.m_precomputedReady);
    QVERIFY(!client.parsePrecomputedSpectrogramFrame(raw).valid);
    client.setSpectralPlot(pan);
    QVERIFY(item.m_precomputedReady);
    client.setSpectralPlot(pan - (1 << 8));
    QVERIFY(!client.parsePrecomputedSpectrogramFrame(raw).valid);
    QVERIFY(!item.m_precomputedReady);

    // Per Channel can be chosen while a pair is showing. The mixed
    // spectrum from before the switch cannot represent its first lane.
    client.setSpectralPlot(0);
    QVERIFY(client.parsePrecomputedSpectrogramFrame(makePrecomputedFrame(32, 1, 2, 0, 12, 42, 8)).valid);
    QVERIFY(item.m_precomputedReady);
    client.setSpectralPlot(pan);
    client.setSpectrogramViewMode(1);
    client.setSpectralPlot(0);
    QVERIFY(!item.m_precomputedReady);
}

void BridgeClientTest::spectrogramViewAnchorsReachTheBackend() {
    const QByteArray encoded = BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(7, 42.5);
    QCOMPARE(encoded.size(), 6 + 17);
    QCOMPARE(qFromLittleEndian<quint16>(encoded.constData()), quint16(78));
    QCOMPARE(qFromLittleEndian<quint32>(encoded.constData() + 2), quint32(17));
    QCOMPARE(qFromLittleEndian<quint64>(encoded.constData() + 6), quint64(7));
    QCOMPARE(encoded.at(14), char(1));
    double seconds = 0.0;
    std::memcpy(&seconds, encoded.constData() + 15, sizeof(seconds));
    QCOMPARE(seconds, 42.5);
    const QByteArray follows = BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(
        7, std::numeric_limits<double>::quiet_NaN());
    QCOMPARE(follows.at(14), char(0));
    std::memcpy(&seconds, follows.constData() + 15, sizeof(seconds));
    QCOMPARE(seconds, 0.0);

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &command) {
        if (qFromLittleEndian<quint16>(command.constData())
            == BinaryBridgeCodec::CmdSetSpectrogramViewAnchor) {
            sent.push_back(command);
        }
        return true;
    };
    SpectrogramViewFollow follow;
    SpectrogramItem left;
    SpectrogramItem right;
    left.setViewFollow(&follow);
    right.setViewFollow(&follow);
    client.registerSpectrogramItem(&left, 0);
    client.registerSpectrogramItem(&right, 1);
    PlaybackClockState state;
    state.trackToken = 7;
    state.anchorSeconds = 10.0;
    follow.clockChanged(state, 0);
    // An 8 s view of a 120 s track, centred where the drag puts it.
    follow.setGeometry(8.0, ViewFollow::Edge{400.0, 400.0}, 120.0, false, 10.0);
    QVERIFY(sent.isEmpty());
    follow.detach(30.0, 0.5);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0], BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(7, 30.0));
    // A drag goes on: its anchors wait for the interval, and the last goes.
    follow.detach(31.0, 0.5);
    follow.detach(32.0, 0.25);
    QCOMPARE(sent.size(), 1);
    QTRY_COMPARE(sent.size(), 2);
    QCOMPARE(sent[1], BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(7, 34.0));
    QTest::qWait(2 * SpectrogramViewFollow::kBackendAnchorIntervalMs);
    QCOMPARE(sent.size(), 2);
    // Once the interval is over, an anchor goes at once.
    follow.detach(33.0, 0.5);
    QCOMPARE(sent.size(), 3);
    QCOMPARE(sent[2], BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(7, 33.0));
    // Following again goes at once, and the anchor waiting goes nowhere.
    follow.detach(33.5, 0.5);
    follow.reattach();
    QCOMPARE(sent.size(), 4);
    QCOMPARE(sent[3], BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(
        7, std::numeric_limits<double>::quiet_NaN()));
    QTest::qWait(2 * SpectrogramViewFollow::kBackendAnchorIntervalMs);
    QCOMPARE(sent.size(), 4);
    client.unregisterSpectrogramItem(&left);
    client.unregisterSpectrogramItem(&right);
}

void BridgeClientTest::spectrogramActivityStopsForAWindowOffScreen() {
    // On Wayland a minimized window, or one whose display is off, keeps its
    // visibility and only stops being exposed. Analysis stops once it has
    // stayed unexposed for a while; a brief unexposure, such as a desktop
    // switch, does not restart it.
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    QQuickWindow window;
    SpectrogramItem view(window.contentItem());
    view.setWidth(320);
    view.setHeight(100);
    client.registerSpectrogramItem(&view, 0);
    window.show();
    QTRY_VERIFY(client.m_spectrogramActive);
    QVERIFY(client.parsePrecomputedSpectrogramFrame(spectrogramFrame(1, 40, 0, 1, 1, true)).valid);
    const qint64 committed = view.m_ring.committedBytes();
    QVERIFY(committed > 0);
    WindowPresence *presence = WindowPresence::of(&window);
    QVERIFY(presence->shown());
    QSignalSpy shownChanges(presence, &WindowPresence::shownChanged);
    bool exposed = true;
    presence->m_isExposed = [&exposed](const QWindow &) { return exposed; };
    const auto expose = [&](bool value) {
        exposed = value;
        QExposeEvent event(value ? QRegion(0, 0, 10, 10) : QRegion());
        QCoreApplication::sendEvent(&window, &event);
    };

    expose(false);
    QVERIFY(presence->shown());
    QVERIFY(presence->m_unexposedGrace.isActive());
    QCOMPARE(presence->m_unexposedGrace.interval(), WindowPresence::kUnexposedGraceMs);
    QCoreApplication::processEvents();
    QVERIFY(client.m_spectrogramActive);
    // Nor does it release the pane's columns.
    QCOMPARE(view.m_ring.committedBytes(), committed);
    expose(true);
    QVERIFY(!presence->m_unexposedGrace.isActive());
    QCOMPARE(shownChanges.size(), 0);

    expose(false);
    QTRY_VERIFY_WITH_TIMEOUT(!presence->shown(), WindowPresence::kUnexposedGraceMs * 3);
    QCOMPARE(shownChanges.size(), 1);
    QTRY_VERIFY(!client.m_spectrogramActive);
    QVERIFY(view.storageReleased());
    QCOMPARE(view.m_ring.committedBytes(), qint64(0));
    QVERIFY(view.m_canvas.isNull());
    // Back on screen, at once.
    expose(true);
    QVERIFY(presence->shown());
    QTRY_VERIFY(client.m_spectrogramActive);
    QVERIFY(!view.storageReleased());
    // Minimized where the platform says so, at once too.
    window.setVisibility(QWindow::Minimized);
    QTRY_VERIFY(!client.m_spectrogramActive);
    QVERIFY(!presence->m_unexposedGrace.isActive());
    client.unregisterSpectrogramItem(&view);
}


void BridgeClientTest::spectrogramPanesOnScreenKeepTheirHistoryWhileAnotherWindowIsAway() {
    // A window minimized while a pane in another stays on screen keeps
    // analysis on, so nothing is released or restarted: the pane on screen
    // keeps the rolling history it shows, the previous track's tail of a
    // gapless transition included, when the other comes back. Only with no
    // pane on screen do the panes release their columns.
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    TestSpectrogramStops stops;
    stops.attach(client);
    QQuickWindow main;
    QQuickWindow viewer;
    main.resize(320, 100);
    viewer.resize(320, 100);
    SpectrogramItem mainPane(main.contentItem());
    SpectrogramItem viewerPane(viewer.contentItem());
    for (SpectrogramItem *pane : {&mainPane, &viewerPane}) {
        pane->setWidth(320);
        pane->setHeight(100);
        pane->setDisplayMode(0);
    }
    client.registerSpectrogramItem(&mainPane, 0);
    client.registerSpectrogramItem(&viewerPane, 1);
    main.show();
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&main));
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    QTRY_VERIFY(client.m_spectrogramActive);
    QCoreApplication::processEvents();
    sent.clear();
    const auto feed = [&client](int columns, int start, quint64 token, quint64 generation, bool reset) {
        QVERIFY(client.parsePrecomputedSpectrogramFrame(
            spectrogramFrame(2, columns, start, token, generation, reset)).valid);
    };
    feed(40, 0, 1, 1, true);

    main.setVisibility(QWindow::Minimized);
    QTRY_VERIFY(!WindowPresence::of(&main)->shown());
    QCoreApplication::processEvents();
    QVERIFY(client.m_spectrogramActive);
    QVERIFY(!mainPane.storageReleased());
    QVERIFY(!viewerPane.storageReleased());
    // The track runs on and into its gapless successor.
    feed(40, 40, 1, 1, false);
    feed(40, 0, 2, 1, false);
    QCOMPARE(viewerPane.m_ringWriteSeq, qint64(120));

    main.showNormal();
    QVERIFY(QTest::qWaitForWindowExposed(&main));
    QTRY_VERIFY(WindowPresence::of(&main)->shown());
    QCoreApplication::processEvents();
    // Nothing restarted analysis, and the viewer's history is as it was.
    QVERIFY(sent.isEmpty());
    QCOMPARE(viewerPane.m_ringOldestSeq, qint64(0));
    QCOMPARE(viewerPane.m_ringWriteSeq, qint64(120));
    QVERIFY(ringHolds(viewerPane, 0, 119, true));
    QCOMPARE(viewerPane.m_ringTrackToken[79], quint64(1));
    QCOMPARE(viewerPane.m_ringTrackToken[80], quint64(2));
    QCOMPARE(viewerPane.ringColumnLocked(79, true)[0], quint8(0x77));
    QVERIFY(ringHolds(mainPane, 0, 119, true));

    // Both away: analysis stops, and both release their columns.
    main.setVisibility(QWindow::Minimized);
    viewer.setVisibility(QWindow::Minimized);
    QTRY_VERIFY(!client.m_spectrogramActive);
    QCOMPARE(sent, QList<QByteArray>{spectrogramActiveCommand(false)});
    for (SpectrogramItem *pane : {&mainPane, &viewerPane}) {
        QVERIFY(pane->storageReleased());
        QCOMPARE(pane->m_ring.committedBytes(), qint64(0));
        QCOMPARE(pane->m_ringCapacity, 0);
        QVERIFY(pane->m_canvas.isNull());
    }
    client.unregisterSpectrogramItem(&mainPane);
    client.unregisterSpectrogramItem(&viewerPane);
}

void BridgeClientTest::spectrogramTrackChangeWhileNoPaneIsShownAllocatesNoRings_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("rolling") << 0;
    QTest::newRow("centered") << 1;
}

void BridgeClientTest::spectrogramTrackChangeWhileNoPaneIsShownAllocatesNoRings() {
    // Behind the waveform view, no pane takes columns: not those still on
    // their way when analysis stops, nor a gapless successor's or Repeat-
    // One's. Shown again, analysis starts a fresh session once, which
    // fills them.
    QFETCH(int, mode);
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    TestSpectrogramStops stops;
    stops.attach(client);
    QQuickWindow window;
    window.resize(320, 200);
    QQuickItem surface(window.contentItem());
    SpectrogramItem left(&surface);
    SpectrogramItem right(&surface);
    for (SpectrogramItem *pane : {&left, &right}) {
        pane->setWidth(320);
        pane->setHeight(100);
        pane->setDisplayMode(mode);
    }
    client.registerSpectrogramItem(&left, 0);
    client.registerSpectrogramItem(&right, 1);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(client.m_spectrogramActive);
    const auto feed = [&client](int columns, int start, quint64 token, quint64 generation, bool reset) {
        QVERIFY(client.parsePrecomputedSpectrogramFrame(
            spectrogramFrame(2, columns, start, token, generation, reset)).valid);
    };
    feed(40, 0, 1, 1, true);
    QVERIFY(left.m_ring.committedBytes() > 0);
    QVERIFY(right.m_ring.committedBytes() > 0);

    sent.clear();
    surface.setVisible(false);
    QTRY_VERIFY(!client.m_spectrogramActive);
    QCOMPARE(sent, QList<QByteArray>{spectrogramActiveCommand(false)});
    // The backend turns off, making generation 3.
    stops = {client.m_spectrogramStopsSent, 3};
    feed(40, 40, 1, 1, false);
    feed(40, 0, 2, 1, false);
    feed(40, 0, 3, 2, true);
    for (SpectrogramItem *pane : {&left, &right}) {
        QCOMPARE(pane->m_ring.committedBytes(), qint64(0));
        QCOMPARE(pane->m_ringCapacity, 0);
        QVERIFY(pane->m_ringColumnId.empty());
        QVERIFY(pane->m_canvas.isNull());
    }

    sent.clear();
    surface.setVisible(true);
    QTRY_VERIFY(client.m_spectrogramActive);
    QCoreApplication::processEvents();
    QCOMPARE(sent, QList<QByteArray>{spectrogramActiveCommand(true)});
    feed(40, 200, 3, 4, true);
    for (SpectrogramItem *pane : {&left, &right}) {
        QVERIFY(pane->m_ring.committedBytes() > 0);
        QVERIFY(pane->m_precomputedReady);
        QCOMPARE(pane->m_precomputedTrackToken, quint64(3));
    }
    if (mode == 0) {
        QCOMPARE(left.m_ringWriteSeq, qint64(40));
        QCOMPARE(left.ringColumnLocked(0, true)[0], quint8(0x11));
    } else {
        QCOMPARE(left.ringColumnLocked(200, false)[0], quint8(0x11));
        QCOMPARE(right.ringColumnLocked(239, false)[0], quint8(0x77));
    }
    client.unregisterSpectrogramItem(&left);
    client.unregisterSpectrogramItem(&right);
}

void BridgeClientTest::spectrogramSessionsBeforeAStopNeverFillReleasedPanes() {
    // Shown again before the frames of the session before are all through,
    // a pane takes none of them: not a seek's or Repeat-One's reset and the
    // columns after it, whether they come before or after the backend has
    // turned off, and not a frame that belongs to no session. Only the
    // session after the stop fills it, and the gate stays open after it.
    for (int mode : {0, 1}) {
        BridgeClient client;
        isolateBridgeClient(client);
        acceptCommands(client);
        TestSpectrogramStops stops;
        stops.attach(client);
        QQuickWindow window;
        window.resize(320, 100);
        SpectrogramItem pane(window.contentItem());
        pane.setWidth(320);
        pane.setHeight(100);
        pane.setDisplayMode(mode);
        client.registerSpectrogramItem(&pane, 0);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY(client.m_spectrogramActive);
        QSignalSpy channels(&client, &BridgeClient::precomputedSpectrogramChannelsReady);
        const auto feed = [&client](int columns, int start, quint64 token, quint64 generation, bool reset) {
            QVERIFY(client.parsePrecomputedSpectrogramFrame(
                spectrogramFrame(1, columns, start, token, generation, reset)).valid);
        };
        feed(40, 0, 1, 5, true);
        QVERIFY(pane.m_ring.committedBytes() > 0);

        // Hidden and shown again before the backend turns off.
        pane.setVisible(false);
        QTRY_VERIFY(!client.m_spectrogramActive);
        QVERIFY(pane.storageReleased());
        pane.setVisible(true);
        QTRY_VERIFY(client.m_spectrogramActive);
        QVERIFY(!pane.storageReleased());
        channels.clear();
        // A seek's session started just before the stop: its reset and
        // columns, newer than any the pane has seen.
        feed(0, 100, 1, 6, true);
        feed(40, 100, 1, 6, false);
        QCOMPARE(pane.m_ring.committedBytes(), qint64(0));
        // The backend turns off, making generation 7; Repeat-One's reset
        // from before it, and a frame of no session, still arrive.
        stops = {client.m_spectrogramStopsSent, 7};
        feed(0, 0, 2, 6, true);
        feed(40, 0, 2, 6, false);
        feed(40, 0, 2, 0, true);
        QCOMPARE(pane.m_ring.committedBytes(), qint64(0));
        QVERIFY(!pane.m_precomputedReady);
        QCOMPARE(channels.size(), 0);

        // The session showing it started.
        feed(0, 300, 2, 8, true);
        feed(40, 300, 2, 8, false);
        QCOMPARE(channels.size(), 2);
        QVERIFY(pane.m_ring.committedBytes() > 0);
        QCOMPARE(pane.m_precomputedCommittedGeneration, quint64(8));
        QVERIFY(!client.m_spectrogramStaleGate);
        if (mode == 0) {
            QCOMPARE(pane.m_ringWriteSeq, qint64(40));
        } else {
            QVERIFY(ringHolds(pane, 300, 339, false));
            QVERIFY(pane.ringColumnLocked(100, false) == nullptr);
        }
        // A seek after it is its own session, newer still.
        feed(0, 500, 2, 9, true);
        feed(40, 500, 2, 9, false);
        QCOMPARE(pane.m_precomputedCommittedGeneration, quint64(9));
        client.unregisterSpectrogramItem(&pane);
    }
}

void BridgeClientTest::spectrogramStopsCountedByTheBackendMatchTheClient() {
    // The client and the backend count the times analysis turned off alike,
    // and the client reads the backend's through the bridge: a client
    // waiting for its stop finds it there.
    BridgeClient client;
    QTRY_VERIFY(client.m_connected);
    // It starts with no pane, and so turns analysis off.
    QTRY_VERIFY(client.m_spectrogramStopsSent >= 1);
    quint64 count = 0;
    quint64 generation = 0;
    QTRY_VERIFY(client.readSpectrogramStops(count, generation)
        && count == client.m_spectrogramStopsSent);
    QQuickWindow window;
    window.resize(320, 100);
    SpectrogramItem pane(window.contentItem());
    client.registerSpectrogramItem(&pane, 0);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(client.m_spectrogramActive);
    const quint64 before = generation;
    window.hide();
    QTRY_VERIFY(!client.m_spectrogramActive);
    QVERIFY(pane.storageReleased());
    QVERIFY(client.m_spectrogramStaleGate);
    QTRY_VERIFY(client.readSpectrogramStops(count, generation)
        && count == client.m_spectrogramStopsSent);
    QVERIFY(generation > before);
    // A frame of the stop's generation is stale; the next is not.
    QVERIFY(client.staleSpectrogramFrame(generation));
    QVERIFY(client.m_spectrogramStopKnown);
    QVERIFY(!client.staleSpectrogramFrame(generation + 1));
    QVERIFY(!client.m_spectrogramStaleGate);
    client.unregisterSpectrogramItem(&pane);
}

void BridgeClientTest::tagJobsKeepUiResponsiveAndDiscardClosedLoads() {
    TagEditorController editor(nullptr);
    auto gate = std::make_shared<QSemaphore>();
    auto started = std::make_shared<QSemaphore>();
    editor.m_executeOperation = [gate, started](TagEditorController::Operation, const QByteArray &,
                                                const TagEditorController::RenameGate &) {
        started->release();
        gate->tryAcquire(1, 5000);
        return QByteArray(R"({"resolvedPaths":["/fixture/song.ac3"],"rows":[]})");
    };
    for (const auto operation : {TagEditorController::Operation::Load,
                                TagEditorController::Operation::Save,
                                TagEditorController::Operation::Rename}) {
        bool completed = false;
        editor.runOperation(operation, {}, [&](const QByteArray &) { completed = true; });
        QTRY_VERIFY(started->available() > 0);
        started->acquire();
        bool uiTick = false;
        QTimer::singleShot(0, &editor, [&]() { uiTick = true; });
        QTRY_VERIFY(uiTick);
        QVERIFY(!completed);
        gate->release();
        QTRY_VERIFY(completed);
    }
    QVERIFY(editor.openForPaths({QStringLiteral("/fixture/song.ac3")}));
    QVERIFY(editor.loading());
    editor.close();
    gate->release();
    QTRY_VERIFY(editor.findChildren<QFutureWatcherBase *>().isEmpty());
    QVERIFY(!editor.isOpen());
    QVERIFY(!editor.loading());
    QVERIFY(editor.loadedPaths().isEmpty());
}

static bool writeTrack(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

void BridgeClientTest::tagEditorLoadsAlbumDiscs_data() {
    QTest::addColumn<bool>("mixed");
    QTest::newRow("disc-only") << false;
    QTest::newRow("mixed") << true;
}

void BridgeClientTest::tagEditorLoadsAlbumDiscs() {
    QFETCH(bool, mixed);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    const QString album = root + QStringLiteral("/Artist/Album/");
    QStringList main{album + QStringLiteral("CD 1/01.flac"), album + QStringLiteral("CD 2/01.flac")};
    if (mixed) {
        main.append(album + QStringLiteral("Intro.flac"));
        main.append(album + QStringLiteral("CD 2/Extra/03.flac"));
    }
    const QString bonus = album + QStringLiteral("Bonus/01.flac");
    for (const QString &path : main + QStringList{bonus}) {
        QVERIFY(QDir().mkpath(QFileInfo(path).path()));
        QVERIFY(writeTrack(path, flacWithComments({QStringLiteral("TITLE=Song")})));
    }
    BridgeClient bridge;
    bridge.addLibraryRoot(root, {});
    QTRY_COMPARE(bridge.libraryTrackCount(), main.size() + 1);
    TagEditorController editor(&bridge);
    for (const bool section : {false, true}) {
        const QString type = section ? QStringLiteral("section") : QStringLiteral("album");
        const QString key = section ? QStringLiteral("section|%1|Artist|Album|Bonus").arg(root)
                                    : QStringLiteral("album|%1|Artist|Album").arg(root);
        QStringList expected = section ? QStringList{bonus} : main;
        const QVariantMap selection{{QStringLiteral("rowType"), type}, {QStringLiteral("key"), key}};
        QVERIFY(editor.openSelection({selection}));
        QTRY_VERIFY(!editor.loading());
        QVERIFY2(editor.isOpen(), qPrintable(editor.statusDetails()));
        QCOMPARE(editor.m_tableModel.rowCount(), expected.size());
        QStringList loaded = editor.loadedPaths();
        loaded.sort();
        expected.sort();
        QCOMPARE(loaded, expected);
        editor.close();
    }
}

void BridgeClientTest::tagEditorKeepsConflictsAndSavesTheOtherFileAgain() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QStringList paths{dir.filePath(QStringLiteral("a.flac")), dir.filePath(QStringLiteral("b.flac"))};
    for (const QString &path : paths) {
        QVERIFY(writeTrack(path, flacWithComments({QStringLiteral("TITLE=Old")})));
    }
    TagEditorController editor(nullptr);
    QVERIFY(editor.openForPaths(paths));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.loadedPaths(), paths);
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Pending"));
    const QByteArray replacement = flacWithComments({QStringLiteral("TITLE=Other")});
    QVERIFY(writeTrack(paths[0], replacement));

    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    for (const QString &title : {QStringLiteral("First"), QStringLiteral("Second")}) {
        editor.setCell(1, QStringLiteral("title"), title);
        QVERIFY(editor.save());
        QTRY_COMPARE(saved.size(), 1);
        QVERIFY(!saved.takeFirst().first().toBool());
        const auto *conflict = editor.m_tableModel.rowAt(0);
        QVERIFY(conflict->dirty);
        QCOMPARE(conflict->title, QStringLiteral("Pending"));
        QCOMPARE(conflict->originalTitle, QStringLiteral("Old"));
        QVERIFY(conflict->errorText.contains(QStringLiteral("changed")));
        QVERIFY(editor.statusDetails().contains(QStringLiteral("Reload")));
        QVERIFY(!editor.m_tableModel.rowAt(1)->dirty);
        QFile other(paths[0]);
        QVERIFY(other.open(QIODevice::ReadOnly));
        QCOMPARE(other.readAll(), replacement);
        QFile written(paths[1]);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QVERIFY(written.readAll().contains("TITLE=" + title.toUtf8()));
    }
}

void BridgeClientTest::tagEditorAsyncFileRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("original.ac3"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray(128, '\0')), qint64(128));
    file.close();
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths({path}));
    QVERIFY(editor.loading());
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.loadedPaths(), QStringList{path});
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Renamed"));
    editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("1"));
    QVERIFY(editor.dirty());
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QVERIFY(editor.saving());
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Must not overwrite"));
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
    QVERIFY(!editor.dirty());
    editor.setSelectedRows({0});
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(editor.renameSelectedFiles());
    QVERIFY(editor.saving());
    QTRY_COMPARE(renamed.size(), 1);
    QVERIFY2(!QFile::exists(path), qPrintable(editor.statusText() + " " + editor.statusDetails()));
    const QString renamedPath = editor.loadedPaths().first();
    QVERIFY(QFile::exists(renamedPath));
    QVERIFY(renamedPath.contains(QStringLiteral("Renamed")));
    editor.reload();
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("title")), QStringLiteral("Renamed"));
}

void BridgeClientTest::tagEditorRenamesThroughTheBridgeGate() {
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    TagEditorController editor(&bridge);
    // Each operation finishes before the next starts, so the worker's writes are visible here.
    auto gated = std::make_shared<QList<bool>>();
    editor.m_executeOperation = [gated](TagEditorController::Operation, const QByteArray &,
                                        const TagEditorController::RenameGate &renameGate) {
        gated->push_back(renameGate != nullptr);
        return QByteArray(R"({"results":[]})");
    };
    const auto run = [&editor](TagEditorController::Operation operation) {
        bool completed = false;
        editor.runOperation(operation, {}, [&](const QByteArray &) { completed = true; });
        return QTest::qWaitFor([&]() { return completed; }, 5000);
    };
    QVERIFY(run(TagEditorController::Operation::Load));
    QVERIFY(run(TagEditorController::Operation::Save));
    QVERIFY(run(TagEditorController::Operation::Rename));
    QCOMPARE(*gated, (QList<bool>{false, false, true}));

    // Without a bridge, renames fall back to the plain rename.
    isolateBridgeClient(bridge);
    QVERIFY(run(TagEditorController::Operation::Rename));
    QCOMPARE(gated->size(), 4);
    QVERIFY(!gated->last());
}

void BridgeClientTest::tagEditorRenameReachesTheBridgeQueue() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/original.ac3");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray(128, '\0')), qint64(128));
    file.close();
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    bridge.appendPaths({path});
    QTRY_COMPARE(bridge.queueLength(), 1);
    QCOMPARE(bridge.queuePathAt(0), path);

    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths({path}));
    QTRY_VERIFY(!editor.loading());
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Renamed"));
    editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("1"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
    editor.setSelectedRows({0});
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(editor.renameSelectedFiles());
    QTRY_COMPARE(renamed.size(), 1);
    const QString renamedPath = editor.loadedPaths().first();
    QVERIFY2(renamedPath != path, qPrintable(editor.statusText() + " " + editor.statusDetails()));
    QVERIFY(QFile::exists(renamedPath));

    // The bridge learned of the rename without a command from the UI.
    QTRY_COMPARE(bridge.queuePathAt(0), renamedPath);
    QCOMPARE(bridge.queueLength(), 1);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::tagEditorSaveSendsOnlyChangedFields() {
    TagEditorController editor(nullptr);
    QByteArray savePayload;
    editor.m_executeOperation = [&savePayload](TagEditorController::Operation operation,
                                               const QByteArray &payload,
                                               const TagEditorController::RenameGate &) {
        if (operation == TagEditorController::Operation::Save) {
            savePayload = payload;
            return QByteArray(R"({"results":[{"path":"/fixture/song.flac","ok":true}],)"
                              R"("successfulPaths":["/fixture/song.flac"]})");
        }
        return QByteArray(R"({"resolvedPaths":["/fixture/song.flac"],"rows":[{)"
                          R"("path":"/fixture/song.flac","title":"Old","artist":"A",)"
                          R"("year":"1997-05-12","genre":"Rock"}]})");
    };
    QVERIFY(editor.openForPaths({QStringLiteral("/fixture/song.flac")}));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("year")), QStringLiteral("1997-05-12"));

    editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Pop"));
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Rock"));
    editor.setCell(0, QStringLiteral("albumArtist"), QStringLiteral("Band"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());

    const QJsonArray rows = QJsonDocument::fromJson(savePayload).object().value(QStringLiteral("rows")).toArray();
    QCOMPARE(rows.size(), 1);
    const QJsonObject row = rows.first().toObject();
    QCOMPARE(row.value(QStringLiteral("changedFields")).toArray(),
             QJsonArray({QStringLiteral("title"), QStringLiteral("albumArtist")}));
    QCOMPARE(row.value(QStringLiteral("year")).toString(), QStringLiteral("1997-05-12"));
    QVERIFY(!editor.dirty());
}

void BridgeClientTest::tagEditorSavesFullDateRowAndKeepsOtherTags() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("song.flac"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray flac = flacWithComments({
        QStringLiteral("TITLE=Old"),
        QStringLiteral("ARTIST=A"),
        QStringLiteral("ARTIST=B"),
        QStringLiteral("DATE=1997-05-12"),
        QStringLiteral("ORIGINALDATE=1995"),
        QStringLiteral("CUSTOM=kept"),
    });
    QCOMPARE(file.write(flac), qint64(flac.size()));
    file.close();
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths({path}));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.rowCount(), 1);
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("year")), QStringLiteral("1997-05-12"));

    editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY2(saved.first().first().toBool(), qPrintable(editor.statusText() + " " + editor.statusDetails()));
    QVERIFY(!editor.dirty());

    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray written = file.readAll();
    file.close();
    for (const char *expected : {"TITLE=New", "ARTIST=A", "ARTIST=B", "DATE=1997-05-12", "ORIGINALDATE=1995", "CUSTOM=kept"}) {
        QVERIFY2(written.contains(expected), expected);
    }
    QVERIFY(written.indexOf("ARTIST=A") < written.indexOf("ARTIST=B"));
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("song.flac")});

    editor.reload();
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("title")), QStringLiteral("New"));
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("year")), QStringLiteral("1997-05-12"));
}

void BridgeClientTest::tagEditorShowsRefusedEditsAndKeepsTheFile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("song.flac"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray flac = flacWithComments({QStringLiteral("TITLE=Old"), QStringLiteral("TRACKNUMBER=1")});
    QCOMPARE(file.write(flac), qint64(flac.size()));
    file.close();
    TagEditorController editor(nullptr);
    QVERIFY(editor.openForPaths({path}));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.rowCount(), 1);

    // A refused value fails the whole row, so the title is not written either.
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("0"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(!saved.first().first().toBool());
    const QString error = QStringLiteral(
        "invalid Track '0' for Vorbis comments: a number must be from 1 to 4294967295; any other label, such as A1 "
        "or Side A, is stored as typed");
    QCOMPARE(editor.m_tableModel.rowAt(0)->errorText, error);
    QVERIFY(editor.dirty());
    QCOMPARE(editor.statusText(), QStringLiteral("Saved 0 files; 1 failed."));
    QCOMPARE(editor.statusDetails(), QStringLiteral("Failed:\n  song.flac: ") + error);
    // The same, in sections, for the Details window to set out.
    QCOMPARE(editor.statusDetailSections(),
             (QVariantList{QVariantMap{{QStringLiteral("heading"), QStringLiteral("Failed:")},
                                       {QStringLiteral("items"),
                                        QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("song.flac")},
                                                                 {QStringLiteral("error"), error}}}},
                                       {QStringLiteral("failed"), true}}}));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), flac);
    file.close();

    // Vorbis comments keep any other track text as typed.
    editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("A-1"));
    editor.setCell(0, QStringLiteral("year"), QStringLiteral("1997-02-29"));
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 2);
    QVERIFY(!saved.last().first().toBool());
    QCOMPARE(editor.m_tableModel.rowAt(0)->errorText,
             QStringLiteral("invalid year '1997-02-29' for Vorbis comments: February 1997 has no day 29"));

    editor.setCell(0, QStringLiteral("year"), QStringLiteral("1997-05"));
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 3);
    QVERIFY2(saved.last().first().toBool(), qPrintable(editor.statusText() + " " + editor.statusDetails()));
    QVERIFY(!editor.dirty());
    QVERIFY(editor.m_tableModel.rowAt(0)->errorText.isEmpty());
    editor.reload();
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("title")), QStringLiteral("New"));
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("trackNo")), QStringLiteral("A-1"));
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("year")), QStringLiteral("1997-05"));
}

void BridgeClientTest::tagEditorLoadReportsUnreadableFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString good = dir.filePath(QStringLiteral("good.ac3"));
    const QString garbage = dir.filePath(QStringLiteral("garbage.flac"));
    for (const auto &[path, bytes] : {std::pair{good, QByteArray(128, '\0')},
                                      std::pair{garbage, QByteArray("not audio")}}) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    }
    TagEditorController editor(nullptr);
    QVERIFY(editor.openForPaths({garbage, good}));
    QTRY_VERIFY(!editor.loading());

    QVERIFY(editor.isOpen());
    QCOMPARE(editor.m_tableModel.rowCount(), 1);
    QCOMPARE(editor.m_tableModel.rowAt(0)->path, good);
    QCOMPARE(editor.statusText(), QStringLiteral("Loaded 1 file; 1 failed."));
    QVERIFY(editor.statusIsError());
    QVERIFY2(editor.statusDetails().startsWith(QStringLiteral("Failed:\n  garbage.flac: ")),
             qPrintable(editor.statusDetails()));
    QCOMPARE(editor.loadedPaths(), (QStringList{garbage, good}));
}

namespace {

// Rows of `count` tracks, `perFolder` to a folder, at /fixture.
QJsonArray tagEditorRows(int count, int perFolder) {
    QJsonArray rows;
    for (int i = 0; i < count; ++i) {
        const QString directory = QStringLiteral("/fixture/Album %1").arg(i / perFolder);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), QStringLiteral("%1/%2.flac").arg(directory).arg(i)},
            {QStringLiteral("fileName"), QStringLiteral("%1.flac").arg(i)},
            {QStringLiteral("directory"), directory},
            {QStringLiteral("title"), QStringLiteral("Song %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("A")},
        });
    }
    return rows;
}

// Loads `rows` into `editor`; later operations answer with `responses`, by
// operation, or with an empty response.
bool loadTagEditorRows(TagEditorController &editor, const QJsonArray &rows,
                       QHash<TagEditorController::Operation, QByteArray> responses = {}) {
    QJsonArray paths;
    for (const QJsonValue &row : rows) {
        paths.push_back(row.toObject().value(QStringLiteral("path")));
    }
    responses.insert(TagEditorController::Operation::Load,
                     QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                               {QStringLiteral("rows"), rows}})
                         .toJson(QJsonDocument::Compact));
    editor.m_executeOperation = [responses](TagEditorController::Operation operation,
                                            const QByteArray &, const TagEditorController::RenameGate &) {
        return responses.value(operation);
    };
    if (!editor.openForPaths({QStringLiteral("/fixture")})) {
        return false;
    }
    return QTest::qWaitFor([&editor]() { return !editor.loading(); });
}

QStringList tagEditorColumn(const TagEditorController &editor, const QString &field) {
    QStringList values;
    for (int row = 0; row < editor.m_tableModel.rowCount(); ++row) {
        values.push_back(editor.m_tableModel.fieldValue(row, field));
    }
    return values;
}

} // namespace

void BridgeClientTest::tagEditorAutoNumberRestartsInEachFolder() {
    TagEditorController editor(nullptr);
    auto rows = tagEditorRows(7, 3);
    auto raw = rows[5].toObject();
    raw.insert(QStringLiteral("directory"), QStringLiteral("file:///fixture/Album%FF"));
    rows[5] = raw;
    auto unicode = rows[6].toObject();
    unicode.insert(QStringLiteral("directory"), QStringLiteral("/fixture/Album\uFFFD"));
    rows[6] = unicode;
    QVERIFY(loadTagEditorRows(editor, rows));
    QCOMPARE(editor.m_tableModel.data(editor.m_tableModel.index(5), TagEditorTableModel::DirectoryRole).toString(),
             QStringLiteral("/fixture/Album\uFFFD"));
    QCOMPARE(editor.m_tableModel.fieldValue(3, QStringLiteral("directory")),
             QStringLiteral("/fixture/Album 1"));

    editor.autoNumber(1, 1, false, false, true, false);
    QCOMPARE(tagEditorColumn(editor, QStringLiteral("trackNo")),
             (QStringList{QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"),
                          QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("1"), QStringLiteral("1")}));

    editor.autoNumber(1, 1, false, false, false, false);
    QCOMPARE(tagEditorColumn(editor, QStringLiteral("trackNo")).last(), QStringLiteral("7"));
    // The folder is shown, not edited.
    editor.setCell(0, QStringLiteral("directory"), QStringLiteral("/elsewhere"));
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("directory")),
             QStringLiteral("/fixture/Album 0"));
}

void BridgeClientTest::tagEditorReportsFailuresAsAProperty() {
    // Renames need a bridge to report them to.
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(loadTagEditorRows(
        editor, tagEditorRows(1, 1),
        {{TagEditorController::Operation::Save,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/0.flac","ok":false,"error":"Fehler"}]})")},
         {TagEditorController::Operation::Rename,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/0.flac","ok":false,"error":"busy"}]})")}}));
    QVERIFY(!editor.statusIsError());
    QSignalSpy status(&editor, &TagEditorController::statusChanged);
    QSignalSpy reported(&editor, &TagEditorController::errorReported);

    // A failure is flagged whatever words describe it.
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(editor.statusIsError());
    QVERIFY(status.size() > 0);
    // The app's error list hears of it, with the file that failed.
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.at(0).at(0).toString(),
             QStringLiteral("Saved 0 files; 1 failed.\n0.flac: Fehler"));

    editor.setSelectedRows({0});
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(editor.renameSelectedFiles());
    QTRY_COMPARE(renamed.size(), 1);
    QVERIFY(editor.statusIsError());
    QCOMPARE(editor.m_tableModel.rowAt(0)->errorText, QStringLiteral("busy"));
    QCOMPARE(reported.size(), 2);
    QCOMPARE(reported.at(1).at(0).toString(),
             QStringLiteral("Renamed 0 files; 1 failed.\n0.flac: busy"));

    // With files of both, what failed comes first, in plain text as in the
    // sections, with each whole message (what failed came last); the error
    // list hears of the failures in that order.
    TagEditorController mixed(nullptr);
    QVERIFY(loadTagEditorRows(
        mixed, tagEditorRows(3, 3),
        {{TagEditorController::Operation::Save,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/2.flac","ok":false,"error":"busy"},)"
                     R"({"path":"/fixture/Album 0/0.flac","ok":true},)"
                     R"json({"path":"/fixture/Album 0/1.flac","ok":false,"error":"denied (os error 13)"}]})json")}}));
    for (int index = 0; index < 3; ++index) {
        mixed.setCell(index, QStringLiteral("title"), QStringLiteral("New"));
    }
    QSignalSpy mixedSaved(&mixed, &TagEditorController::saveFinished);
    QSignalSpy mixedReports(&mixed, &TagEditorController::errorReported);
    QVERIFY(mixed.save());
    QTRY_COMPARE(mixedSaved.size(), 1);
    QCOMPARE(mixed.statusDetails(),
             QStringLiteral("Failed:\n  1.flac: denied (os error 13)\n  2.flac: busy\n\nSucceeded:\n  0.flac"));
    const QVariantList sections = mixed.statusDetailSections();
    QCOMPARE(sections.size(), 2);
    QVERIFY(sections.first().toMap().value(QStringLiteral("failed")).toBool());
    QCOMPARE(mixedReports.size(), 1);
    QCOMPARE(mixedReports.first().first().toString(),
             QStringLiteral("Saved 1 file; 2 failed.\n1.flac: denied (os error 13)\n2.flac: busy"));

    // A success whose wording mentions errors is not a failure.
    TagEditorController succeeding(nullptr);
    QJsonArray rows = tagEditorRows(1, 1);
    QJsonObject row = rows.first().toObject();
    row.insert(QStringLiteral("path"), QStringLiteral("/fixture/error failed.flac"));
    rows[0] = row;
    QVERIFY(loadTagEditorRows(
        succeeding, rows,
        {{TagEditorController::Operation::Save,
          QByteArray(R"({"results":[{"path":"/fixture/error failed.flac","ok":true}]})")}}));
    succeeding.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    QSignalSpy succeeded(&succeeding, &TagEditorController::saveFinished);
    QSignalSpy succeededReports(&succeeding, &TagEditorController::errorReported);
    QVERIFY(succeeding.save());
    QTRY_COMPARE(succeeded.size(), 1);
    QVERIFY(succeeded.first().first().toBool());
    QVERIFY(succeeding.statusDetails().contains(QStringLiteral("error failed.flac")));
    QVERIFY(!succeeding.statusIsError());
    QCOMPARE(succeededReports.size(), 0);
}

// Each code the backend sends (its test of the same list is in
// src/edit_failure.rs) has its words, after a save as after a rename, and
// the error's words have no say: the same code gives the same cause beside
// any of them, and no code gives none, whatever they say.
void BridgeClientTest::tagEditorPutsACauseCodeInWords_data() {
    QTest::addColumn<QString>("code");
    QTest::addColumn<QString>("cause");
    const auto row = [](const char *code, const QString &cause) {
        QTest::newRow(code) << QString::fromLatin1(code) << cause;
    };
    row("folderNotWritable", QStringLiteral("You don’t have permission to write in this folder:"));
    row("fileNotWritable", QStringLiteral("You don’t have permission to change this file."));
    row("fileNotReplaceable", QStringLiteral("You don’t have permission to replace this file."));
    row("fileNotReadable", QStringLiteral("You don’t have permission to read this file."));
    row("readOnlyFileSystem", QStringLiteral("The file system is read-only."));
    row("noSpace", QStringLiteral("There isn’t enough free space on the disk."));
    row("renameNotPermitted", QStringLiteral("Renaming stopped: you don’t have permission."));
    row("renameReadOnlyFileSystem", QStringLiteral("Renaming stopped: a file system is read-only."));
    row("renameNoSpace", QStringLiteral("Renaming stopped: there isn’t enough free space."));
    row("renameStoppedElsewhere", QStringLiteral("Not renamed: renaming stopped at another file."));
    row("renameUndone", QStringLiteral("Renamed back: renaming stopped at another file."));
    row("renameNotUndone",
        QStringLiteral("Renaming stopped at another file, and this file couldn’t be renamed back."));
    row("aCodeOfALaterBackend", QString());
    QTest::newRow("no code") << QString() << QString();
}

void BridgeClientTest::tagEditorPutsACauseCodeInWords() {
    QFETCH(QString, code);
    QFETCH(QString, cause);
    for (const QString &error : {
             QStringLiteral("failed to create temporary file in /fixture: Permission denied (os error 13)"),
             QStringLiteral("failed to copy /fixture/0.flac: No space left on device (os error 28)"),
             QStringLiteral("Lupa evätty"),
         }) {
        QJsonObject result{{QStringLiteral("path"), QStringLiteral("/fixture/Album 0/0.flac")},
                           {QStringLiteral("ok"), false},
                           {QStringLiteral("error"), error}};
        if (!code.isEmpty()) {
            result.insert(QStringLiteral("cause"), code);
        }
        const QByteArray response =
            QJsonDocument(QJsonObject{{QStringLiteral("results"), QJsonArray{result}}}).toJson(QJsonDocument::Compact);
        BridgeClient bridge;
        isolateBridgeClient(bridge);
        TagEditorController editor(&bridge);
        QVERIFY(loadTagEditorRows(editor, tagEditorRows(1, 1),
                                  {{TagEditorController::Operation::Save, response},
                                   {TagEditorController::Operation::Rename, response}}));
        const auto shownAsFailed = [&](bool saving) {
            const QVariantMap item = editor.statusDetailSections().value(0).toMap().value(QStringLiteral("items"))
                                         .toList().value(0).toMap();
            // A save's cause about the folder leads in to the file's folder,
            // which the details name on a line of their own; no other names
            // one, and a rename, which has no such cause, keeps the sentence.
            const bool namesFolder = saving && code == QLatin1String("folderNotWritable");
            QCOMPARE(item.value(QStringLiteral("cause")).toString(),
                     !saving && code == QLatin1String("folderNotWritable")
                         ? QStringLiteral("You don’t have permission to write in this folder.")
                         : cause);
            QCOMPARE(item.contains(QStringLiteral("cause")), !cause.isEmpty());
            QCOMPARE(item.value(QStringLiteral("folder")).toString(),
                     namesFolder ? QStringLiteral("/fixture/Album 0") : QString());
            QCOMPARE(item.contains(QStringLiteral("folder")), namesFolder);
            // The system's text stays verbatim.
            QCOMPARE(item.value(QStringLiteral("error")).toString(), error);
            QCOMPARE(editor.m_tableModel.rowAt(0)->errorText, error);
        };
        editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
        QSignalSpy saved(&editor, &TagEditorController::saveFinished);
        QVERIFY(editor.save());
        QTRY_COMPARE(saved.size(), 1);
        shownAsFailed(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        editor.setSelectedRows({0});
        QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
        QVERIFY(editor.renameSelectedFiles());
        QTRY_COMPARE(renamed.size(), 1);
        shownAsFailed(false);
        if (QTest::currentTestFailed()) {
            return;
        }
    }
}

// The backend's codes as they reach the editor: real saves and renames of
// files whose permissions, or the folder's, refuse them. A rename stops at
// the first file, and the second is left as it was (#741).
void BridgeClientTest::tagEditorShowsTheCauseOfARealFailure_data() {
    QTest::addColumn<int>("fileMode");
    QTest::addColumn<int>("folderMode");
    QTest::addColumn<bool>("rename");
    QTest::addColumn<QString>("cause");
    QTest::addColumn<QString>("secondCause");
    const int file = int(QFile::ReadOwner | QFile::WriteOwner);
    const int folder = int(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    const int readOnlyFolder = int(QFile::ReadOwner | QFile::ExeOwner);
    const auto row = [](const char *name, int fileMode, int folderMode, bool rename, const QString &cause,
                        const QString &secondCause) {
        QTest::newRow(name) << fileMode << folderMode << rename << cause << secondCause;
    };
    const QString notWritable = QStringLiteral("You don’t have permission to change this file.");
    row("read-only file", int(QFile::ReadOwner), folder, false, notWritable, notWritable);
    const QString folderNotWritable = QStringLiteral("You don’t have permission to write in this folder:");
    row("read-only folder", file, readOnlyFolder, false, folderNotWritable, folderNotWritable);
    const QString notReadable = QStringLiteral("You don’t have permission to read this file.");
    row("unreadable file", int(QFile::WriteOwner), folder, false, notReadable, notReadable);
    row("rename in a read-only folder", file, readOnlyFolder, true,
        QStringLiteral("Renaming stopped: you don’t have permission."),
        QStringLiteral("Not renamed: renaming stopped at another file."));
}

void BridgeClientTest::tagEditorShowsTheCauseOfARealFailure() {
    QFETCH(int, fileMode);
    QFETCH(int, folderMode);
    QFETCH(bool, rename);
    QFETCH(QString, cause);
    QFETCH(QString, secondCause);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString folder = dir.filePath(QStringLiteral("album"));
    QVERIFY(QDir().mkpath(folder));
    const QStringList paths{folder + QStringLiteral("/a.flac"), folder + QStringLiteral("/b.flac")};
    for (qsizetype index = 0; index < paths.size(); ++index) {
        QFile file(paths.at(index));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray flac = flacWithComments(
            {QStringLiteral("TITLE=Song %1").arg(index + 1), QStringLiteral("TRACKNUMBER=%1").arg(index + 1)});
        QCOMPARE(file.write(flac), qint64(flac.size()));
    }
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths(paths));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.m_tableModel.rowCount(), 2);

    const auto restorePermissions = qScopeGuard([&] {
        QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        for (const QString &path : paths) {
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
        }
    });
    // Changing the file mode also changes the loaded revision. For
    // folder failures, change only the folder.
    if (folderMode & QFile::WriteOwner) {
        for (const QString &path : paths) {
            QVERIFY(QFile::setPermissions(path, QFileDevice::Permissions::fromInt(fileMode)));
        }
    }
    QVERIFY(QFile::setPermissions(folder, QFileDevice::Permissions::fromInt(folderMode)));
    const QFileInfo fileInfo(paths.first());
    if (fileInfo.isReadable() && fileInfo.isWritable() && QFileInfo(folder).isWritable()) {
        QSKIP("The user may write to any file, such as root.");
    }

    if (rename) {
        editor.selectAllRows();
        QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
        QVERIFY(editor.renameSelectedFiles());
        QTRY_COMPARE(renamed.size(), 1);
    } else {
        editor.setCell(0, QStringLiteral("title"), QStringLiteral("New"));
        editor.setCell(1, QStringLiteral("title"), QStringLiteral("New"));
        QSignalSpy saved(&editor, &TagEditorController::saveFinished);
        QVERIFY(editor.save());
        QTRY_COMPARE(saved.size(), 1);
    }
    const QVariantList items =
        editor.statusDetailSections().value(0).toMap().value(QStringLiteral("items")).toList();
    QCOMPARE(items.size(), 2);
    QHash<QString, QString> causes;
    for (const QVariant &item : items) {
        const QVariantMap values = item.toMap();
        causes.insert(values.value(QStringLiteral("name")).toString(),
                      values.value(QStringLiteral("cause")).toString());
        QVERIFY(!values.value(QStringLiteral("error")).toString().isEmpty());
        // The folder the cause is about, which the details name.
        QCOMPARE(values.value(QStringLiteral("folder")).toString(),
                 values.value(QStringLiteral("cause")).toString().endsWith(QStringLiteral("in this folder:"))
                     ? folder
                     : QString());
    }
    QCOMPARE(causes.value(QStringLiteral("a.flac")), cause);
    QCOMPARE(causes.value(QStringLiteral("b.flac")), secondCause);
}

void BridgeClientTest::tagEditorKeepsExtraValuesUntilTheirFieldIsSaved() {
    QJsonArray rows = tagEditorRows(2, 2);
    QJsonObject first = rows.first().toObject();
    first.insert(QStringLiteral("extraValues"),
                 QJsonObject{{QStringLiteral("artist"), QJsonArray{QStringLiteral("B")}},
                             {QStringLiteral("genre"), QJsonArray{QStringLiteral("Jazz")}}});
    rows[0] = first;
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(
        editor, rows,
        {{TagEditorController::Operation::Save,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/0.flac","ok":true}]})")}}));
    const auto extras = [&editor]() {
        return editor.m_tableModel.data(editor.m_tableModel.index(0),
                                        TagEditorTableModel::ExtraValuesRole).toMap();
    };
    QCOMPARE(extras().value(QStringLiteral("artist")).toStringList(), QStringList{QStringLiteral("B")});

    // Both rows are edited when none is selected; one of them has more artists.
    QCOMPARE(editor.extraValuesNote(QStringLiteral("artist")),
             QStringLiteral("1 of these files has more than one value. Editing replaces them all "
                            "with the one above."));
    QVERIFY(editor.extraValuesNote(QStringLiteral("title")).isEmpty());
    editor.setSelectedRows({0});
    QCOMPARE(editor.extraValuesNote(QStringLiteral("artist")),
             QStringLiteral("Also: B. Editing replaces every value with the one above."));

    // A changed artist will replace them, so they are not shown; changing it
    // back shows them again.
    editor.setCell(0, QStringLiteral("artist"), QStringLiteral("C"));
    QVERIFY(!extras().contains(QStringLiteral("artist")));
    QVERIFY(extras().contains(QStringLiteral("genre")));
    QVERIFY(editor.extraValuesNote(QStringLiteral("artist")).isEmpty());
    editor.setCell(0, QStringLiteral("artist"), QStringLiteral("A"));
    QVERIFY(extras().contains(QStringLiteral("artist")));

    // Once saved, the file holds one artist.
    editor.setCell(0, QStringLiteral("artist"), QStringLiteral("C"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
    QVERIFY(!editor.m_tableModel.rowAt(0)->extraValues.contains(QStringLiteral("artist")));
    QVERIFY(editor.m_tableModel.rowAt(0)->extraValues.contains(QStringLiteral("genre")));
    editor.setCell(0, QStringLiteral("artist"), QStringLiteral("A"));
    QVERIFY(!extras().contains(QStringLiteral("artist")));
}

// The table's Status column takes room only while a row has a status, so
// the editor tells whether a row holds an error of a failed save or rename,
// and when that changes.
void BridgeClientTest::tagEditorTellsWhetherARowHasAnError() {
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(editor, tagEditorRows(3, 3)));
    TagEditorTableModel &model = editor.m_tableModel;
    QSignalSpy changes(&editor, &TagEditorController::rowErrorsChanged);
    QVERIFY(!editor.hasRowErrors());
    const QString first = model.rowAt(0)->path;
    const QString second = model.rowAt(1)->path;

    model.applySaveResults({{first, QStringLiteral("refused")}, {second, QStringLiteral("refused")}}, {});
    QVERIFY(editor.hasRowErrors());
    QCOMPARE(changes.size(), 1);
    // An edit clears its row's error; the other row still has one.
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Edited"));
    QVERIFY(editor.hasRowErrors());
    QCOMPARE(changes.size(), 1);
    editor.setCell(1, QStringLiteral("title"), QStringLiteral("Edited"));
    QVERIFY(!editor.hasRowErrors());
    QCOMPARE(changes.size(), 2);

    model.applyRenameResults({}, {{second, QStringLiteral("exists")}});
    QVERIFY(editor.hasRowErrors());
    QCOMPARE(changes.size(), 3);
    model.clearErrors();
    QVERIFY(!editor.hasRowErrors());
    QCOMPARE(changes.size(), 4);

    model.applySaveResults({{first, QStringLiteral("refused")}}, {});
    QCOMPARE(changes.size(), 5);
    editor.close();
    QVERIFY(!editor.hasRowErrors());
    QCOMPARE(changes.size(), 6);
}

// A row's error says whether a rename or a save failed, for its Status
// cell: "Not renamed" or "Not saved".
void BridgeClientTest::tagEditorTellsWhetherARowsRenameFailed() {
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(editor, tagEditorRows(3, 3)));
    TagEditorTableModel &model = editor.m_tableModel;
    const QString first = model.rowAt(0)->path;
    const QString second = model.rowAt(1)->path;
    const auto renameFailed = [&model](int row) {
        return model.data(model.index(row), TagEditorTableModel::RenameFailedRole).toBool();
    };
    const auto error = [&model](int row) {
        return model.data(model.index(row), TagEditorTableModel::ErrorRole).toString();
    };
    QVERIFY(model.roleNames().values().contains("renameFailed"));
    QVERIFY(!renameFailed(0) && !renameFailed(1));

    model.applyRenameResults({}, {{first, QStringLiteral("exists")}});
    QCOMPARE(error(0), QStringLiteral("exists"));
    QVERIFY(renameFailed(0));
    // A save that fails after it: the save's error.
    model.applySaveResults({{first, QStringLiteral("refused")}, {second, QStringLiteral("refused")}}, {});
    QCOMPARE(error(0), QStringLiteral("refused"));
    QVERIFY(!renameFailed(0));
    QVERIFY(!renameFailed(1));
    // A rename that fails after it: the rename's.
    model.applyRenameResults({}, {{second, QStringLiteral("exists")}});
    QVERIFY(renameFailed(1));
    // An edit clears it, as it clears the error; so does a clean slate.
    editor.setCell(1, QStringLiteral("title"), QStringLiteral("Edited"));
    QCOMPARE(error(1), QString());
    QVERIFY(!renameFailed(1));
    model.applyRenameResults({}, {{first, QStringLiteral("exists")}});
    model.clearErrors();
    QVERIFY(!renameFailed(0));
}

void BridgeClientTest::tagEditorSelectionIsAModelRole() {
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(editor, tagEditorRows(6, 6)));
    TagEditorTableModel &model = editor.m_tableModel;
    const auto selected = [&model]() {
        QList<int> rows;
        for (int row = 0; row < model.rowCount(); ++row) {
            if (model.data(model.index(row), TagEditorTableModel::SelectedRole).toBool()) {
                rows.push_back(row);
            }
        }
        return rows;
    };
    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    QSignalSpy selection(&editor, &TagEditorController::selectionChanged);

    editor.selectRange(4, 1);
    QCOMPARE(selected(), (QList<int>{1, 2, 3, 4}));
    QCOMPARE(editor.selectedCount(), 4);
    QCOMPARE(changed.size(), 1);
    QCOMPARE(changed.first().at(2).value<QList<int>>(), QList<int>{TagEditorTableModel::SelectedRole});

    editor.toggleRowSelected(2);
    QCOMPARE(selected(), (QList<int>{1, 3, 4}));
    editor.toggleRowSelected(5);
    QCOMPARE(selected(), (QList<int>{1, 3, 4, 5}));

    // Selecting everything notifies the rows that change, in runs.
    changed.clear();
    editor.selectAllRows();
    QCOMPARE(selected(), (QList<int>{0, 1, 2, 3, 4, 5}));
    QCOMPARE(changed.size(), 2);
    QCOMPARE(editor.selectedCount(), 6);

    editor.setSelectedRows({});
    QVERIFY(selected().isEmpty());
    QCOMPARE(selection.size(), 5);
    editor.close();
    QCOMPARE(editor.selectedCount(), 0);
}

void BridgeClientTest::tagEditorEditsOfManyRowsAnnounceOnce() {
    constexpr int kRows = 2000;
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(editor, tagEditorRows(kRows, 10)));
    QVariantList rows;
    for (int row = 0; row < kRows; ++row) {
        rows.push_back(row);
    }
    QSignalSpy summary(&editor, &TagEditorController::bulkSummaryChanged);
    QSignalSpy dirty(&editor, &TagEditorController::dirtyChanged);

    editor.applyBulkFieldToRows(rows, QStringLiteral("album"), QStringLiteral("One"));

    // Each announcement makes every field editor summarize the edited rows.
    QCOMPARE(summary.size(), 1);
    QCOMPARE(dirty.size(), 1);
    QVERIFY(editor.dirty());
    QCOMPARE(editor.bulkValue(QStringLiteral("album")), QStringLiteral("One"));
}

void BridgeClientTest::tagEditorTellsMixedValuesApartFromText() {
    QJsonArray rows = tagEditorRows(3, 3);
    // Every row's album is the text the dialog shows for mixed values.
    for (qsizetype i = 0; i < rows.size(); ++i) {
        QJsonObject row = rows[i].toObject();
        row.insert(QStringLiteral("album"), QStringLiteral("<keep>"));
        rows[i] = row;
    }
    TagEditorController editor(nullptr);
    QVERIFY(loadTagEditorRows(editor, rows));
    editor.selectAllRows();

    // The rows share their artist and album, the album being that text.
    QVERIFY(!editor.bulkValueMixed(QStringLiteral("artist")));
    QCOMPARE(editor.bulkValue(QStringLiteral("artist")), QStringLiteral("A"));
    QVERIFY(!editor.bulkValueMixed(QStringLiteral("album")));
    QCOMPARE(editor.bulkValue(QStringLiteral("album")), QStringLiteral("<keep>"));
    // Their titles differ, which the flag tells, not a text in any language.
    QVERIFY(editor.bulkValueMixed(QStringLiteral("title")));
    QCOMPARE(editor.bulkValue(QStringLiteral("title")), QString());

    editor.setSelectedRows({1});
    QVERIFY(!editor.bulkValueMixed(QStringLiteral("title")));
    QCOMPARE(editor.bulkValue(QStringLiteral("title")), QStringLiteral("Song 1"));
}

void BridgeClientTest::tagEditorRenameKeepsRowsInPlace() {
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(loadTagEditorRows(
        editor, tagEditorRows(3, 3),
        {{TagEditorController::Operation::Rename,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/1.flac","ok":true,)"
                     R"("newPath":"/fixture/Album 0/01 Song 1.flac"}]})")}}));
    editor.setSelectedRows({1});
    QSignalSpy reset(&editor.m_tableModel, &QAbstractItemModel::modelReset);
    QSignalSpy changed(&editor.m_tableModel, &QAbstractItemModel::dataChanged);
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);

    QVERIFY(editor.renameSelectedFiles());
    QTRY_COMPARE(renamed.size(), 1);

    QCOMPARE(reset.size(), 0);
    QCOMPARE(changed.size(), 1);
    QCOMPARE(editor.m_tableModel.rowAt(1)->fileName, QStringLiteral("01 Song 1.flac"));
    QCOMPARE(editor.loadedPaths().at(1), QStringLiteral("/fixture/Album 0/01 Song 1.flac"));
    QCOMPARE(editor.selectedRows(), QVariantList{1});
    QVERIFY(editor.m_tableModel.rowAt(1)->selected);
    QVERIFY(!editor.statusIsError());
}

void BridgeClientTest::aRenamePreviewOfRowsLoadedAgainIsOutOfDate() {
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(loadTagEditorRows(
        editor, tagEditorRows(2, 2),
        {{TagEditorController::Operation::PreviewRename,
          QByteArray(R"({"results":[{"path":"/fixture/Album 0/1.flac","ok":true,)"
                     R"("newPath":"/fixture/Album 0/01 Song 1.flac"}]})")},
         {TagEditorController::Operation::Rename, QByteArray(R"({"results":[]})")}}));
    editor.setSelectedRows({0});
    QSignalSpy previewed(&editor, &TagEditorController::renamePreviewReady);
    QVERIFY(editor.previewRenameSelectedFiles());
    QTRY_COMPARE(previewed.size(), 1);

    // The files are read again: what the preview showed may be gone.
    editor.reload();
    QTRY_VERIFY(!editor.loading());
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(!editor.renamePreviewedFiles());
    QVERIFY(!editor.saving());
    QVERIFY(editor.statusIsError());
    QVERIFY2(editor.statusText().contains(QStringLiteral("out of date")),
             qPrintable(editor.statusText()));
    QCOMPARE(renamed.size(), 0);

    // A fresh preview can be renamed, once.
    editor.setSelectedRows({0});
    QVERIFY(editor.previewRenameSelectedFiles());
    QTRY_COMPARE(previewed.size(), 2);
    QVERIFY(editor.renamePreviewedFiles());
    QTRY_COMPARE(renamed.size(), 1);
    QVERIFY(!editor.renamePreviewedFiles());
}

void BridgeClientTest::tagEditorExitDoesNotWaitForAStalledSave() {
    auto started = std::make_shared<QSemaphore>();
    auto stalled = std::make_shared<QSemaphore>();
    auto finished = std::make_shared<QSemaphore>();
    auto editor = std::make_unique<TagEditorController>(nullptr);
    QVERIFY(loadTagEditorRows(*editor, tagEditorRows(1, 1)));
    editor->m_executeOperation = [started, stalled, finished](TagEditorController::Operation,
                                                              const QByteArray &,
                                                              const TagEditorController::RenameGate &) {
        started->release();
        // Storage that does not answer, for longer than any exit may take.
        stalled->tryAcquire(1, 30000);
        finished->release();
        return QByteArray();
    };
    editor->setCell(0, QStringLiteral("title"), QStringLiteral("New"));
    QVERIFY(editor->save());
    QCOMPARE(editor->operationFiles(), QStringList{QStringLiteral("0.flac")});

    // The application waits for its global pool at exit however long its
    // work takes, so the save must not run there.
    QVERIFY(started->tryAcquire(1, 10000));
    QCOMPARE(QThreadPool::globalInstance()->activeThreadCount(), 0);

    // Destruction returns while the save is still stalled, without waiting
    // for it to end, rather than within a time a busy machine might miss.
    editor.reset();
    QCOMPARE(finished->available(), 0);

    stalled->release();
    QVERIFY(finished->tryAcquire(1, 5000));
}

// The same bytes go through the Rust parser and encoders in ffi/tests/protocol.rs.
void BridgeClientTest::bridgeProtocolMatchesRust() {
    using namespace BinaryBridgeCodec;
    QFile file(QStringLiteral(FERROUS_UI_SOURCE_DIR "/tests/bridge_protocol.json"));
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
    const auto fixtures = QJsonDocument::fromJson(file.readAll()).object();
    const auto bytes = [&](const char *name) {
        return QByteArray::fromHex(fixtures.value(QLatin1String(name)).toString().toLatin1());
    };

    constexpr quint64 token = 0x0102030405060708ULL;
    QCOMPARE(fixtures.value(QStringLiteral("maxPayloadBytes")).toInt(), int(kMaxCommandPayloadBytes));
    QCOMPARE(encodeCommandU32(CmdSaveState, 0x12345678), bytes("CmdSaveState"));
    QCOMPARE(encodeCommandQueueSearch(0x1234abcd, QStringLiteral("café")), bytes("CmdSetQueueSearchQuery"));
    QCOMPARE(encodeCommandU8(CmdToggleChannelMute, 4), bytes("CmdToggleChannelMute"));
    QCOMPARE(encodeCommandU8(CmdSoloChannel, 5), bytes("CmdSoloChannel"));
    QCOMPARE(encodeChannelLevel(token, 3, ChannelSilence), bytes("CmdSetChannelLevel"));
    QCOMPARE(encodeCommandU64(CmdResetChannelLevels, token), bytes("CmdResetChannelLevels"));
    QCOMPARE(encodeMoggMode(token, true), bytes("CmdSetMoggMode"));
    QCOMPARE(encodeChannelPan(token, 6, -87), bytes("CmdSetChannelPan"));
    QCOMPARE(encodeCommandU64(CmdResetChannelPans, token), bytes("CmdResetChannelPans"));

    QString error;
    DecodedSnapshot save;
    QVERIFY2(decodeSnapshotPacket(bytes("SectionStateSaved"), &save, &error), qPrintable(error));
    QVERIFY(save.hasStateSaved);
    QCOMPARE(save.stateSaveRequestId, 0x12345678u);
    QVERIFY(!save.stateSaved);
    QCOMPARE(save.stateSaveSubjects, QuitSaveSettings | QuitSaveScrobbles);
    const QList<QuitSaveReason> reasons{{QuitSaveCauseNoSpace, QStringLiteral("/test/é")},
                                        {QuitSaveCauseBusy, {}}};
    QCOMPARE(save.stateSaveReasons, reasons);
    QCOMPARE(save.stateSaveDetail, QStringLiteral("full\nbusy"));

    DecodedSnapshot search;
    QVERIFY2(decodeSnapshotPacket(bytes("SectionQueueSearch"), &search, &error), qPrintable(error));
    QVERIFY(search.queueSearch.present);
    QCOMPARE(search.queueSearch.seq, 0x1234abcdu);
    QCOMPARE(search.queueSearch.revision, token);
    QCOMPARE(search.queueSearch.bestRow, 7);
    QCOMPARE(search.queueSearch.rows, QList<int>({2, 7, 9000}));

    DecodedSnapshot channels;
    QVERIFY2(decodeSnapshotPacket(bytes("SectionPlayback"), &channels, &error), qPrintable(error));
    QVERIFY(channels.playback.present);
    QCOMPARE(channels.playback.trackToken, token);
    QCOMPARE(channels.playback.mutedChannelsMask, 2u);
    QCOMPARE(channels.playback.soloedChannelsMask, 8u);
    QCOMPARE(channels.playback.channelLevels, QList<int>({0, 12, ChannelSilence}));
    QVERIFY(channels.playback.automaticMoggLayout);
    QCOMPARE(channels.playback.panChannels, 6);
    QCOMPARE(channels.playback.channelPans, QList<int>({-87, 100}));
}

void BridgeClientTest::batchRemovalCodecPreservesIndices() {
    const QByteArray bytes = BinaryBridgeCodec::encodeCommandRemoveMany(5, {9, 5, 1});
    QCOMPARE(bytes.size(), 30);
    QCOMPARE(qFromLittleEndian<quint16>(bytes.constData()), quint16(63));
    QCOMPARE(qFromLittleEndian<quint32>(bytes.constData() + 2), quint32(24));
    QCOMPARE(qFromLittleEndian<quint64>(bytes.constData() + 6), quint64(5));
    QCOMPARE(qFromLittleEndian<quint32>(bytes.constData() + 14), quint32(3));
    QCOMPARE(qFromLittleEndian<quint32>(bytes.constData() + 18), quint32(9));
    QCOMPARE(qFromLittleEndian<quint32>(bytes.constData() + 22), quint32(5));
    QCOMPARE(qFromLittleEndian<quint32>(bytes.constData() + 26), quint32(1));
}

namespace {

// Reads a path list command as the Rust decoder does: a u16 id, a u32
// payload length, a u32 count, then u32-length UTF-8 strings.
bool decodePathListCommand(const QByteArray &command, quint16 *cmdId, QStringList *paths) {
    if (command.size() < BinaryBridgeCodec::kCommandHeaderBytes + 4) {
        return false;
    }
    const auto *bytes = reinterpret_cast<const uchar *>(command.constData());
    *cmdId = qFromLittleEndian<quint16>(bytes);
    if (qFromLittleEndian<quint32>(bytes + 2) != command.size() - BinaryBridgeCodec::kCommandHeaderBytes) {
        return false;
    }
    qsizetype offset = BinaryBridgeCodec::kCommandHeaderBytes;
    const quint32 count = qFromLittleEndian<quint32>(bytes + offset);
    offset += 4;
    paths->clear();
    for (quint32 i = 0; i < count; ++i) {
        if (offset + 4 > command.size()) {
            return false;
        }
        const quint32 len = qFromLittleEndian<quint32>(bytes + offset);
        offset += 4;
        if (offset + len > command.size()) {
            return false;
        }
        paths->push_back(QString::fromUtf8(command.constData() + offset, len));
        offset += len;
    }
    return offset == command.size();
}

// 65,534 ASCII bytes, then characters of 2, 3, and 4 bytes that straddle
// the 65,535 bytes a u16 length could hold.
QString stringPastTheOldLengthLimit() {
    return QString(65534, QLatin1Char('a')) + QStringLiteral("é€😀tail");
}

} // namespace

void BridgeClientTest::savedWindowGeometryIsFittedToTheScreens() {
    const QRect laptop(0, 0, 1280, 680);
    const QRect monitor(1280, -200, 2560, 1400);
    const QSize minimum(870, 550);
    const auto fit = [&](const QRect &saved, const QList<QRect> &screens) {
        return BridgeClient::fitWindowToScreens(saved, screens, minimum);
    };
    // A window on a screen stays where it was.
    QCOMPARE(fit(QRect(100, 50, 1000, 600), {laptop, monitor}), QRect(100, 50, 1000, 600));
    QCOMPARE(fit(QRect(1500, 0, 1800, 1000), {laptop, monitor}), QRect(1500, 0, 1800, 1000));
    // One partly off its screen moves onto it whole.
    QCOMPARE(fit(QRect(900, 600, 1000, 600), {laptop}), QRect(280, 80, 1000, 600));
    QCOMPARE(fit(QRect(-300, -40, 1000, 600), {laptop}), QRect(0, 0, 1000, 600));
    // One saved on the monitor that is gone opens in the middle of the
    // laptop's screen, no larger than it.
    QCOMPARE(fit(QRect(1500, 0, 1800, 1000), {laptop}), QRect(0, 0, 1280, 680));
    QCOMPARE(fit(QRect(5000, 3000, 1000, 600), {laptop}), QRect(140, 40, 1000, 600));
    // It goes to the screen it overlaps most.
    QCOMPARE(fit(QRect(1000, 100, 1000, 600), {laptop, monitor}), QRect(1280, 100, 1000, 600));
    // A window smaller than its minimum grows to it where there is room.
    QCOMPARE(fit(QRect(10, 10, 400, 300), {laptop}), QRect(10, 10, 870, 550));
    // Without screens to fit it to, it is left as it was.
    QCOMPARE(fit(QRect(5000, 3000, 1000, 600), {}), QRect(5000, 3000, 1000, 600));
}

void BridgeClientTest::windowLayoutIsSentAsTheBackendReadsIt() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    const auto f32 = [](const char *bytes) {
        const quint32 bits = qFromLittleEndian<quint32>(bytes);
        float value = 0;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    };

    client.setWindowLayout(QVariantMap{
        {QStringLiteral("x"), -1920},
        {QStringLiteral("y"), 24.4},
        {QStringLiteral("width"), 1280},
        {QStringLiteral("height"), 700},
        {QStringLiteral("maximized"), true},
        {QStringLiteral("sidebarWidthRatio"), 0.3},
        {QStringLiteral("queueHeightRatio"), 0.6},
        {QStringLiteral("visualizationMode"), 1},
        {QStringLiteral("followCurrentTrack"), false},
        {QStringLiteral("panesLocked"), true},
    });
    // Without a geometry, with shares that are not numbers and a mode out
    // of range.
    client.setWindowLayout(QVariantMap{
        {QStringLiteral("width"), 0},
        {QStringLiteral("height"), 700},
        {QStringLiteral("sidebarWidthRatio"), std::numeric_limits<double>::quiet_NaN()},
        {QStringLiteral("visualizationMode"), 7},
    });
    QCOMPARE(sent.size(), 2);
    for (const QByteArray &command : sent) {
        QCOMPARE(command.size(), BinaryBridgeCodec::kCommandHeaderBytes + 29);
        QCOMPARE(qFromLittleEndian<quint16>(command.constData()),
                 quint16(BinaryBridgeCodec::CmdSetWindowLayout));
        QCOMPARE(qFromLittleEndian<quint32>(command.constData() + 2), quint32(29));
    }
    const char *first = sent[0].constData() + BinaryBridgeCodec::kCommandHeaderBytes;
    QCOMPARE(quint8(first[0]), quint8(1));
    QCOMPARE(qFromLittleEndian<qint32>(first + 1), qint32(-1920));
    QCOMPARE(qFromLittleEndian<qint32>(first + 5), qint32(24));
    QCOMPARE(qFromLittleEndian<quint32>(first + 9), quint32(1280));
    QCOMPARE(qFromLittleEndian<quint32>(first + 13), quint32(700));
    QCOMPARE(quint8(first[17]), quint8(1));
    QCOMPARE(f32(first + 18), 0.3F);
    QCOMPARE(f32(first + 22), 0.6F);
    QCOMPARE(quint8(first[26]), quint8(1));
    QCOMPARE(quint8(first[27]), quint8(0));
    QCOMPARE(quint8(first[28]), quint8(1));

    const char *second = sent[1].constData() + BinaryBridgeCodec::kCommandHeaderBytes;
    QCOMPARE(quint8(second[0]), quint8(0));
    QCOMPARE(quint8(second[17]), quint8(0));
    QVERIFY(f32(second + 18) < 0.0F);
    QVERIFY(f32(second + 22) < 0.0F);
    QCOMPARE(quint8(second[26]), quint8(3));
    // Following the current track is the default, and unlocked panes.
    QCOMPARE(quint8(second[27]), quint8(1));
    QCOMPARE(quint8(second[28]), quint8(0));
}

void BridgeClientTest::savedWindowLayoutIsDecodedAndFittedToTheScreens() {
    // The backend lays the section out as the command that sets it.
    BinaryBridgeCodec::WindowLayout saved;
    saved.hasGeometry = true;
    saved.x = 5000;
    saved.y = 3000;
    saved.width = 1000;
    saved.height = 600;
    saved.maximized = true;
    saved.sidebarWidthRatio = 0.25F;
    saved.visualizationMode = 1;
    saved.followCurrentTrack = false;
    saved.panesLocked = true;
    const QByteArray section = BinaryBridgeCodec::encodeCommandWindowLayout(saved).mid(
        BinaryBridgeCodec::kCommandHeaderBytes);
    QByteArray packet;
    QDataStream header(&packet, QIODevice::WriteOnly);
    header.setByteOrder(QDataStream::LittleEndian);
    header << quint32(0xFE550001u) << quint32(16 + section.size())
           << quint16(BinaryBridgeCodec::SectionWindowLayout) << quint16(0)
           << quint32(section.size());
    packet.append(section);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error), qPrintable(error));
    QVERIFY(decoded.hasWindowLayout);

    // Saved on a monitor that is gone: centred on the laptop's screen.
    const QVariantMap layout =
        BridgeClient::windowLayoutMap(decoded.windowLayout, {QRect(0, 0, 1280, 680)});
    QCOMPARE(layout.value(QStringLiteral("x")).toInt(), 140);
    QCOMPARE(layout.value(QStringLiteral("y")).toInt(), 40);
    QCOMPARE(layout.value(QStringLiteral("width")).toInt(), 1000);
    QCOMPARE(layout.value(QStringLiteral("height")).toInt(), 600);
    QCOMPARE(layout.value(QStringLiteral("maximized")).toBool(), true);
    QCOMPARE(layout.value(QStringLiteral("sidebarWidthRatio")).toDouble(), 0.25);
    QVERIFY(!layout.contains(QStringLiteral("queueHeightRatio")));
    QCOMPARE(layout.value(QStringLiteral("visualizationMode")).toInt(), 1);
    QCOMPARE(layout.value(QStringLiteral("followCurrentTrack")).toBool(), false);
    QCOMPARE(layout.value(QStringLiteral("panesLocked")).toBool(), true);

    // Without a geometry, the window manager places the window.
    decoded.windowLayout.hasGeometry = false;
    QVERIFY(!BridgeClient::windowLayoutMap(decoded.windowLayout, {QRect(0, 0, 1280, 680)})
                 .contains(QStringLiteral("width")));

    // A section of another length is refused.
    QByteArray truncated = packet;
    truncated.chop(1);
    qToLittleEndian<quint32>(quint32(16 + section.size() - 1), truncated.data() + 4);
    qToLittleEndian<quint32>(quint32(section.size() - 1), truncated.data() + 12);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(truncated, &decoded, &error));
}

namespace {

// A snapshot packet of one section.
QByteArray packetWithSection(quint16 section, const QByteArray &payload) {
    QByteArray packet;
    QDataStream header(&packet, QIODevice::WriteOnly);
    header.setByteOrder(QDataStream::LittleEndian);
    header << quint32(0xFE550001u) << quint32(16 + payload.size()) << section << quint16(0)
           << quint32(payload.size());
    packet.append(payload);
    return packet;
}

// The settings section as the backend lays it out, with the queue's column
// widths and their generation at its end unless `widths` is empty, as older
// backends send it.
QByteArray settingsSectionPayload(const QList<quint16> &widths, quint32 generation = 0) {
    QByteArray payload;
    QDataStream out(&payload, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.setFloatingPointPrecision(QDataStream::SinglePrecision);
    out << 1.0F << quint32(8192) << quint8(0) << 132.0F << quint8(0) << quint8(0) << qint32(0);
    // System media controls through library watching.
    for (int flag = 0; flag < 10; ++flag) {
        out << quint8(1);
    }
    for (const quint16 width : widths) {
        out << width;
    }
    if (!widths.isEmpty()) {
        out << generation;
    }
    return payload;
}

// A settings snapshot with the queue's column widths at `generation`, as
// decodeSettingsSection gives it.
BinaryBridgeCodec::DecodedSnapshot columnWidthsSnapshot(
    const BinaryBridgeCodec::QueueColumnWidths &widths, quint32 generation) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.hasQueueColumnWidths = true;
    snapshot.settings.queueColumnWidths = widths;
    snapshot.settings.queueColumnWidthsGeneration = generation;
    return snapshot;
}

// The widths and generation command 72 carries.
struct SentColumnWidths {
    QList<quint16> widths;
    quint32 generation{0};
};

SentColumnWidths sentColumnWidths(const QByteArray &command) {
    const char *payload = command.constData() + BinaryBridgeCodec::kCommandHeaderBytes;
    return {{qFromLittleEndian<quint16>(payload), qFromLittleEndian<quint16>(payload + 2),
             qFromLittleEndian<quint16>(payload + 4)},
            qFromLittleEndian<quint32>(payload + 6)};
}

} // namespace

void BridgeClientTest::queueColumnWidthsAreSentAsTheBackendReadsThem() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changed(&client, &BridgeClient::queueColumnWidthsChanged);
    QVERIFY(client.queueColumnWidths().isEmpty());

    client.setQueueColumnWidth(QStringLiteral("album"), 240);
    client.setQueueColumnWidth(QStringLiteral("length"), 80);
    // Unchanged, out of range, or of a column there is not: nothing is sent.
    client.setQueueColumnWidth(QStringLiteral("length"), 80);
    client.setQueueColumnWidth(QStringLiteral("artist"), 15);
    client.setQueueColumnWidth(QStringLiteral("artist"), 4097);
    client.setQueueColumnWidth(QStringLiteral("title"), 200);
    client.setQueueColumnWidth(QStringLiteral("artist"), 0);
    // 0 restores the default.
    client.setQueueColumnWidth(QStringLiteral("album"), 0);
    QCOMPARE(sent.size(), 3);
    QCOMPARE(changed.count(), 3);
    QCOMPARE(client.queueColumnWidths(), (QVariantMap{{QStringLiteral("length"), 80}}));

    for (const QByteArray &command : sent) {
        QCOMPARE(command.size(), BinaryBridgeCodec::kCommandHeaderBytes + 10);
        QCOMPARE(qFromLittleEndian<quint16>(command.constData()),
                 quint16(BinaryBridgeCodec::CmdSetQueueColumnWidths));
        QCOMPARE(qFromLittleEndian<quint32>(command.constData() + 2), quint32(10));
    }
    // Every column, with a new generation each time.
    QCOMPARE(sentColumnWidths(sent[0]).widths, (QList<quint16>{0, 240, 0}));
    QCOMPARE(sentColumnWidths(sent[1]).widths, (QList<quint16>{0, 240, 80}));
    QCOMPARE(sentColumnWidths(sent[2]).widths, (QList<quint16>{0, 0, 80}));
    QCOMPARE(sentColumnWidths(sent[0]).generation, quint32(1));
    QCOMPARE(sentColumnWidths(sent[1]).generation, quint32(2));
    QCOMPARE(sentColumnWidths(sent[2]).generation, quint32(3));
}

// The volume shows what the UI asked for from the time it asks, and the
// backend's again once a snapshot says the backend has taken every request:
// a snapshot it built before then still has the volume from before, which
// showed the volume slider at 0 and the muted glyph for some 50 ms after an
// unmute. A change the backend makes, as one made outside the app, shows
// once it has.
void BridgeClientTest::volumeShowsTheRequestUntilTheBackendHasTakenIt() {
    // The settings section ends with the count, after the stretch setting;
    // older backends end it before, and their volume is taken as it is.
    {
        QByteArray payload = settingsSectionPayload({300, 190, 0}, 12);
        payload.append(QByteArray(4, '\1'));
        BinaryBridgeCodec::DecodedSnapshot older;
        QString error;
        QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                     packetWithSection(BinaryBridgeCodec::SectionSettings, payload), &older, &error),
                 qPrintable(error));
        QVERIFY(!older.settings.hasVolumeRequestsTaken);
        QByteArray count(8, '\0');
        qToLittleEndian<quint64>(Q_UINT64_C(0x0102030405060708), count.data());
        BinaryBridgeCodec::DecodedSnapshot decoded;
        QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                     packetWithSection(BinaryBridgeCodec::SectionSettings, payload + count), &decoded,
                     &error),
                 qPrintable(error));
        QVERIFY(decoded.settings.hasVolumeRequestsTaken);
        QCOMPARE(decoded.settings.volumeRequestsTaken, Q_UINT64_C(0x0102030405060708));
        // A part of a count, or more after it, is no section.
        QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload + count.left(4)), &decoded,
            &error));
        QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload + count + '\0'), &decoded,
            &error));
    }

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    bool sending = true;
    client.m_sendCommandOverride = [&sent, &sending](const QByteArray &payload) {
        if (sending) {
            sent.push_back(payload);
        }
        return sending;
    };
    // Every volume the client shows, as it shows it.
    QList<double> shown;
    QObject::connect(&client, &BridgeClient::volumeChanged, &client,
                     [&shown, &client]() { shown.push_back(client.volume()); });
    const auto backendSnapshot = [](double volume, quint64 taken) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.settings.present = true;
        snapshot.settings.volume = static_cast<float>(volume);
        snapshot.settings.hasVolumeRequestsTaken = true;
        snapshot.settings.volumeRequestsTaken = taken;
        return snapshot;
    };
    const auto sentVolume = [](const QByteArray &command) {
        return qFromLittleEndian<double>(command.constData() + BinaryBridgeCodec::kCommandHeaderBytes);
    };
    client.processBinarySnapshot(backendSnapshot(0.6, 0));
    QCOMPARE(client.volume(), double(0.6F));
    shown.clear();

    // Mute: 0 at once, before any snapshot, and sent.
    client.setVolume(0.0);
    QCOMPARE(shown, (QList<double>{0.0}));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(BinaryBridgeCodec::CmdSetVolume));
    QCOMPARE(sentVolume(sent[0]), 0.0);
    // A snapshot the backend built before it took the mute keeps it.
    client.processBinarySnapshot(backendSnapshot(0.6, 0));
    QCOMPARE(client.volume(), 0.0);
    client.processBinarySnapshot(backendSnapshot(0.0, 1));
    QCOMPARE(client.volume(), 0.0);

    // Unmute: the volume at once, and no snapshot built before the backend
    // took it shows the 0 from before.
    client.setVolume(0.6);
    QCOMPARE(client.volume(), 0.6);
    QCOMPARE(sentVolume(sent[1]), 0.6);
    client.processBinarySnapshot(backendSnapshot(0.0, 1));
    QCOMPARE(client.volume(), 0.6);
    // The backend's, within the rounding of its float, is the volume shown.
    client.processBinarySnapshot(backendSnapshot(0.6, 2));
    QCOMPARE(client.volume(), 0.6);
    QCOMPARE(shown, (QList<double>{0.0, 0.6}));

    // A change of the backend's own, once it has taken every request.
    client.processBinarySnapshot(backendSnapshot(0.3, 2));
    QCOMPARE(client.volume(), double(0.3F));
    // A volume that cannot be sent, or that is not a number, is not shown.
    sending = false;
    client.setVolume(0.9);
    sending = true;
    client.setVolume(std::numeric_limits<double>::quiet_NaN());
    QCOMPARE(client.volume(), double(0.3F));
    QCOMPARE(sent.size(), 2);
    client.processBinarySnapshot(backendSnapshot(0.5, 2));
    QCOMPARE(client.volume(), double(0.5F));
    // An older backend's volume is taken as it is.
    BinaryBridgeCodec::DecodedSnapshot older;
    older.settings.present = true;
    older.settings.volume = 0.25F;
    client.processBinarySnapshot(older);
    QCOMPARE(client.volume(), double(0.25F));
}

namespace {

// The settings that end the settings section, in their order there: an
// older backend's section ends before one, which then has its default.
enum class TailSetting { FrequencyCap, ScrobbleProgress, TitleStrip, StretchShortTracks };
// Their defaults, in that order: the cap off, the scrobble progress shown,
// the title strip off, as for a new install, and short tracks stretched.
constexpr std::array<bool, 4> kTailSettingDefaults{false, true, false, true};

bool decodedTailSetting(const BinaryBridgeCodec::DecodedSnapshot &decoded, TailSetting setting) {
    switch (setting) {
    case TailSetting::FrequencyCap:
        return decoded.settings.spectrogramFrequencyCap;
    case TailSetting::ScrobbleProgress:
        return decoded.settings.lastFmShowScrobbleProgress;
    case TailSetting::TitleStrip:
        return decoded.settings.showFullscreenTitleStrip;
    case TailSetting::StretchShortTracks:
        return decoded.settings.stretchShortTracks;
    }
    return false;
}

void setDecodedTailSetting(BinaryBridgeCodec::DecodedSnapshot &decoded, TailSetting setting, bool value) {
    switch (setting) {
    case TailSetting::FrequencyCap:
        decoded.settings.spectrogramFrequencyCap = value;
        break;
    case TailSetting::ScrobbleProgress:
        decoded.settings.lastFmShowScrobbleProgress = value;
        break;
    case TailSetting::TitleStrip:
        decoded.settings.showFullscreenTitleStrip = value;
        break;
    case TailSetting::StretchShortTracks:
        decoded.settings.stretchShortTracks = value;
        break;
    }
}

bool clientTailSetting(const BridgeClient &client, TailSetting setting) {
    switch (setting) {
    case TailSetting::FrequencyCap:
        return client.spectrogramFrequencyCap();
    case TailSetting::ScrobbleProgress:
        return client.lastFmShowScrobbleProgress();
    case TailSetting::TitleStrip:
        return client.showFullscreenTitleStrip();
    case TailSetting::StretchShortTracks:
        return client.stretchShortTracks();
    }
    return false;
}

void setClientTailSetting(BridgeClient &client, TailSetting setting, bool value) {
    switch (setting) {
    case TailSetting::FrequencyCap:
        client.setSpectrogramFrequencyCap(value);
        break;
    case TailSetting::ScrobbleProgress:
        client.setLastFmShowScrobbleProgress(value);
        break;
    case TailSetting::TitleStrip:
        client.setShowFullscreenTitleStrip(value);
        break;
    case TailSetting::StretchShortTracks:
        client.setStretchShortTracks(value);
        break;
    }
}

quint16 tailSettingCommand(TailSetting setting) {
    switch (setting) {
    case TailSetting::FrequencyCap:
        return BinaryBridgeCodec::CmdSetSpectrogramFrequencyCap;
    case TailSetting::ScrobbleProgress:
        return BinaryBridgeCodec::CmdSetLastFmShowScrobbleProgress;
    case TailSetting::TitleStrip:
        return BinaryBridgeCodec::CmdSetShowFullscreenTitleStrip;
    case TailSetting::StretchShortTracks:
        return BinaryBridgeCodec::CmdSetStretchShortTracks;
    }
    return 0;
}

} // namespace

void BridgeClientTest::settingsAreSentAndDecodedAsTheBackendHasThem_data() {
    QTest::addColumn<int>("setting");
    QTest::addColumn<QString>("key");
    QTest::addColumn<quint16>("command");
    QTest::newRow("frequency cap") << int(TailSetting::FrequencyCap)
                                   << QStringLiteral("spectrogramFrequencyCap") << quint16(73);
    QTest::newRow("scrobble progress") << int(TailSetting::ScrobbleProgress)
                                       << QStringLiteral("lastFmShowScrobbleProgress") << quint16(75);
    QTest::newRow("title strip") << int(TailSetting::TitleStrip)
                                 << QStringLiteral("showFullscreenTitleStrip") << quint16(76);
    QTest::newRow("stretch short tracks") << int(TailSetting::StretchShortTracks)
                                          << QStringLiteral("stretchShortTracks") << quint16(77);
}

// Each setting that ends the settings section decodes after the one before
// it, the settings before it keep theirs, and only those after it may
// follow; an older backend's section ends before it, and it has its
// default. The client starts at the default, sends a change at once, and
// takes the backend's value.
void BridgeClientTest::settingsAreSentAndDecodedAsTheBackendHasThem() {
    QFETCH(int, setting);
    QFETCH(QString, key);
    QFETCH(quint16, command);
    const auto tail = static_cast<TailSetting>(setting);
    const bool fallback = kTailSettingDefaults.at(static_cast<size_t>(setting));
    QCOMPARE(tailSettingCommand(tail), command);

    // The section as an older backend sends it, up to the setting.
    QByteArray older = settingsSectionPayload({300, 190, 0}, 12);
    for (int earlier = 0; earlier < setting; ++earlier) {
        older.append(kTailSettingDefaults.at(static_cast<size_t>(earlier)) ? '\1' : '\0');
    }
    for (const bool value : {false, true}) {
        const QByteArray payload = older + QByteArray(1, value ? '\1' : '\0');
        BinaryBridgeCodec::DecodedSnapshot decoded;
        QString error;
        QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                     packetWithSection(BinaryBridgeCodec::SectionSettings, payload), &decoded,
                     &error),
                 qPrintable(error));
        QCOMPARE(decodedTailSetting(decoded, tail), value);
        QCOMPARE(decoded.settings.queueColumnWidthsGeneration, quint32(12));
        for (int earlier = 0; earlier < setting; ++earlier) {
            QCOMPARE(decodedTailSetting(decoded, static_cast<TailSetting>(earlier)),
                     kTailSettingDefaults.at(static_cast<size_t>(earlier)));
        }
        // Those after it, absent, have their defaults.
        for (size_t later = static_cast<size_t>(setting) + 1; later < kTailSettingDefaults.size(); ++later) {
            QCOMPARE(decodedTailSetting(decoded, static_cast<TailSetting>(later)), kTailSettingDefaults.at(later));
        }
        // Only the settings after it may follow it.
        const auto after = static_cast<int>(kTailSettingDefaults.size()) - setting;
        QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload + QByteArray(after, '\0')),
            &decoded, &error));
    }
    BinaryBridgeCodec::DecodedSnapshot decodedOlder;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionSettings, older), &decodedOlder, &error),
             qPrintable(error));
    QCOMPARE(decodedTailSetting(decodedOlder, tail), fallback);

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changed(&client, &BridgeClient::snapshotChanged);
    QCOMPARE(clientTailSetting(client, tail), fallback);
    QCOMPARE(client.settingDefaults().value(key).toBool(), fallback);
    setClientTailSetting(client, tail, !fallback);
    QCOMPARE(clientTailSetting(client, tail), !fallback);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0].size(), BinaryBridgeCodec::kCommandHeaderBytes + 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), command);
    QCOMPARE(sent[0].at(BinaryBridgeCodec::kCommandHeaderBytes), char(fallback ? 0 : 1));
    if (tail == TailSetting::StretchShortTracks) {
        QTRY_VERIFY(changed.count() > 0);
    }

    // The backend's value wins.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    setDecodedTailSetting(snapshot, tail, fallback);
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(clientTailSetting(client, tail), fallback);
}

namespace {

// Last.fm's status as the backend lays it out: see push_lastfm_status in
// src/frontend_bridge/ffi.rs.
struct LastFmStatusFields {
    quint8 kind{0};
    quint8 failure{0};
    qint32 code{0};
    quint32 count{0};
    quint32 delayMs{0};
    QByteArray text;
    QByteArray title;
    quint8 queueLoadProblem{0};
    QByteArray queueLoadPath;
    QByteArray queueLoadReason;
    quint8 queueSaveFailed{0};
    QByteArray queueSavePath;
    QByteArray queueSaveReason;
};

// The Last.fm section as the backend lays it out, with `status` and 4
// scrobbles dropped; without `indicator`, as older backends send it.
QByteArray lastFmSectionPayload(bool indicator, quint8 paused, quint8 state, quint8 ineligibility,
                                quint32 listenedMs, quint32 thresholdMs, const QByteArray &message,
                                const LastFmStatusFields &status = {}) {
    QByteArray payload;
    QDataStream out(&payload, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    const auto string = [&out](const QByteArray &text) {
        out << quint32(text.size());
        out.writeRawData(text.constData(), static_cast<int>(text.size()));
    };
    out << quint8(1) << quint8(1) << quint8(2) << quint32(3);
    string("tester");
    out << status.kind << status.failure << status.code << status.count << status.delayMs;
    string(status.text);
    string(status.title);
    out << status.queueLoadProblem;
    string(status.queueLoadPath);
    string(status.queueLoadReason);
    out << status.queueSaveFailed;
    string(status.queueSavePath);
    string(status.queueSaveReason);
    string("");
    if (indicator) {
        out << paused << state << ineligibility << listenedMs << thresholdMs;
        string(message);
        out << quint32(4);
    }
    return payload;
}

// The status line `client` words for `status`, sent in a snapshot.
QString wordedLastFmStatus(BridgeClient &client, const LastFmStatusFields &status) {
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    if (!BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionLastFm,
                              lastFmSectionPayload(true, 0, 0, 0, 0, 0, "", status)),
            &decoded, &error)) {
        return QStringLiteral("<undecodable: %1>").arg(error);
    }
    client.processBinarySnapshot(decoded);
    return client.lastFmStatusText();
}

} // namespace

void BridgeClientTest::lastFmScrobbleIndicatorIsDecodedAsTheBackendSendsIt() {
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionLastFm,
                                   lastFmSectionPayload(true, 1, 5, 0, 61250, 120000,
                                                        "offline for testing")),
                 &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.lastfm.present);
    QCOMPARE(decoded.lastfm.username, QStringLiteral("tester"));
    QCOMPARE(decoded.lastfm.pendingScrobbleCount, 3);
    QVERIFY(decoded.lastfm.scrobblingPaused);
    QCOMPARE(decoded.lastfm.scrobbleState, int(BinaryBridgeCodec::ScrobbleStateWaiting));
    QCOMPARE(decoded.lastfm.scrobbleIneligibility, int(BinaryBridgeCodec::ScrobbleIneligibilityNone));
    QCOMPARE(decoded.lastfm.scrobbleListenedMs, quint32(61250));
    QCOMPARE(decoded.lastfm.scrobbleThresholdMs, quint32(120000));
    QCOMPARE(decoded.lastfm.scrobbleMessage, QStringLiteral("offline for testing"));
    QCOMPARE(decoded.lastfm.droppedScrobbleCount, quint32(4));

    // Every state and reason the backend has; nothing past them.
    for (quint8 state = 0; state <= BinaryBridgeCodec::ScrobbleStateLast; ++state) {
        QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionLastFm,
                              lastFmSectionPayload(true, 0, state, 2, 0, 0, "")),
            &decoded, &error));
        QCOMPARE(decoded.lastfm.scrobbleState, int(state));
        QCOMPARE(decoded.lastfm.scrobbleIneligibility,
                 int(BinaryBridgeCodec::ScrobbleIneligibilityMissingTags));
    }
    // A play that ended before its scrobble point.
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm,
                          lastFmSectionPayload(true, 0, 6, 3, 30000, 120000, "")),
        &decoded, &error));
    QCOMPARE(decoded.lastfm.scrobbleState, int(BinaryBridgeCodec::ScrobbleStateIneligible));
    QCOMPARE(decoded.lastfm.scrobbleIneligibility,
             int(BinaryBridgeCodec::ScrobbleIneligibilityEndedEarly));
    QCOMPARE(decoded.lastfm.scrobbleListenedMs, quint32(30000));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm,
                          lastFmSectionPayload(true, 0, BinaryBridgeCodec::ScrobbleStateLast + 1, 0,
                                               0, 0, "")),
        &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm,
                          lastFmSectionPayload(true, 0, 1,
                                               BinaryBridgeCodec::ScrobbleIneligibilityLast + 1,
                                               0, 0, "")),
        &decoded, &error));
    // Truncated, or with more after it.
    const QByteArray whole = lastFmSectionPayload(true, 0, 1, 0, 10, 20, "abc");
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm, whole.left(whole.size() - 1)),
        &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm, whole + QByteArray(1, '\0')),
        &decoded, &error));

    // Older backends end the section before it: nothing playing, not paused.
    BinaryBridgeCodec::DecodedSnapshot older;
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionLastFm,
                          lastFmSectionPayload(false, 0, 0, 0, 0, 0, "")),
        &older, &error));
    QVERIFY(older.lastfm.present);
    QVERIFY(!older.lastfm.scrobblingPaused);
    QCOMPARE(older.lastfm.droppedScrobbleCount, quint32(0));
    QCOMPARE(older.lastfm.scrobbleState, int(BinaryBridgeCodec::ScrobbleStateIdle));
}

void BridgeClientTest::lastFmScrobbleIndicatorFollowsSnapshotsAndPausingIsSent() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changes(&client, &BridgeClient::lastFmScrobbleChanged);
    QVERIFY(!client.lastFmScrobblingPaused());
    QCOMPARE(client.lastFmScrobbleState(), 0);

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.lastfm.present = true;
    snapshot.lastfm.authState = 2;
    snapshot.lastfm.scrobbleState = BinaryBridgeCodec::ScrobbleStateListening;
    snapshot.lastfm.scrobbleListenedMs = 30000;
    snapshot.lastfm.scrobbleThresholdMs = 120000;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.schedulePollChanges();
    QCOMPARE(client.lastFmScrobbleState(), int(BinaryBridgeCodec::ScrobbleStateListening));
    QCOMPARE(client.lastFmScrobbleListenedMs(), 30000);
    QCOMPARE(client.lastFmScrobbleThresholdMs(), 120000);
    QTRY_COMPARE(changes.count(), 1);

    // A snapshot with the same scrobble progress tells nothing new.
    client.resetPollChanges();
    client.processBinarySnapshot(snapshot);
    client.schedulePollChanges();
    QTest::qWait(80);
    QCOMPARE(changes.count(), 1);

    snapshot.lastfm.scrobbleState = BinaryBridgeCodec::ScrobbleStateFailed;
    snapshot.lastfm.scrobbleMessage = QStringLiteral("refused for testing");
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.schedulePollChanges();
    QTRY_COMPARE(changes.count(), 2);
    QCOMPARE(client.lastFmScrobbleMessage(), QStringLiteral("refused for testing"));

    // The scrobbles the backend dropped unsent.
    QCOMPARE(client.lastFmDroppedScrobbleCount(), 0);
    QSignalSpy snapshotChanges(&client, &BridgeClient::snapshotChanged);
    snapshot.lastfm.droppedScrobbleCount = 3;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.schedulePollChanges();
    QCOMPARE(client.lastFmDroppedScrobbleCount(), 3);
    QTRY_VERIFY(snapshotChanges.count() > 0);

    // Pausing is sent at once, and the backend confirms it.
    client.setLastFmScrobblingPaused(true);
    QVERIFY(client.lastFmScrobblingPaused());
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0].size(), BinaryBridgeCodec::kCommandHeaderBytes + 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(74));
    QCOMPARE(quint16(BinaryBridgeCodec::CmdSetLastFmScrobblingPaused), quint16(74));
    QCOMPARE(sent[0].at(BinaryBridgeCodec::kCommandHeaderBytes), char(1));
    QTRY_COMPARE(changes.count(), 3);
    snapshot.lastfm.scrobblingPaused = true;
    client.processBinarySnapshot(snapshot);
    QVERIFY(client.lastFmScrobblingPaused());
    client.setLastFmScrobblingPaused(false);
    QCOMPARE(sent.size(), 2);
    QCOMPARE(sent[1].at(BinaryBridgeCodec::kCommandHeaderBytes), char(0));
    QVERIFY(!client.lastFmScrobblingPaused());

    // A snapshot without the section leaves it as it was.
    BinaryBridgeCodec::DecodedSnapshot playbackOnly;
    playbackOnly.playback.present = true;
    client.processBinarySnapshot(playbackOnly);
    QCOMPARE(client.lastFmScrobbleState(), int(BinaryBridgeCodec::ScrobbleStateFailed));
    QCOMPARE(client.lastFmDroppedScrobbleCount(), 3);
}

void BridgeClientTest::lastFmStatusIsDecodedAsTheBackendSendsIt() {
    LastFmStatusFields status;
    status.kind = BinaryBridgeCodec::LastFmStatusRetrying;
    status.failure = BinaryBridgeCodec::LastFmRequestFailureUnreadableReply;
    status.code = 502;
    status.count = 7;
    status.delayMs = 120000;
    status.text = "connection closed";
    status.title = "unused";
    status.queueLoadProblem = BinaryBridgeCodec::LastFmQueueLoadUnreadable;
    status.queueLoadPath = "/config/lastfm_queue.json";
    status.queueLoadReason = "Is a directory (os error 21)";
    status.queueSaveFailed = 1;
    status.queueSavePath = "/config/lastfm_queue.json";
    status.queueSaveReason = "Permission denied (os error 13)";
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionLastFm,
                                   lastFmSectionPayload(true, 0, 0, 0, 0, 0, "", status)),
                 &decoded, &error),
             qPrintable(error));
    const BinaryBridgeCodec::DecodedLastFmStatus &got = decoded.lastfm.status;
    QCOMPARE(got.kind, int(BinaryBridgeCodec::LastFmStatusRetrying));
    QCOMPARE(got.failure, int(BinaryBridgeCodec::LastFmRequestFailureUnreadableReply));
    QCOMPARE(got.code, 502);
    QCOMPARE(got.count, quint32(7));
    QCOMPARE(got.delayMs, quint32(120000));
    QCOMPARE(got.text, QStringLiteral("connection closed"));
    QCOMPARE(got.title, QStringLiteral("unused"));
    QCOMPARE(got.queueLoadProblem, int(BinaryBridgeCodec::LastFmQueueLoadUnreadable));
    QCOMPARE(got.queueLoadPath, QStringLiteral("/config/lastfm_queue.json"));
    QCOMPARE(got.queueLoadReason, QStringLiteral("Is a directory (os error 21)"));
    QVERIFY(got.queueSaveFailed);
    QCOMPARE(got.queueSavePath, QStringLiteral("/config/lastfm_queue.json"));
    QCOMPARE(got.queueSaveReason, QStringLiteral("Permission denied (os error 13)"));
    // The fields after the status are where they were.
    QCOMPARE(decoded.lastfm.username, QStringLiteral("tester"));
    QCOMPARE(decoded.lastfm.authUrl, QString());
    QCOMPARE(decoded.lastfm.droppedScrobbleCount, quint32(4));

    // A kind the decoder doesn't know is refused, whichever it is.
    const auto refused = [](LastFmStatusFields fields) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        QString ignored;
        return !BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionLastFm,
                              lastFmSectionPayload(true, 0, 0, 0, 0, 0, "", fields)),
            &snapshot, &ignored);
    };
    LastFmStatusFields past;
    past.kind = BinaryBridgeCodec::LastFmStatusLast + 1;
    QVERIFY(refused(past));
    past = {};
    past.failure = BinaryBridgeCodec::LastFmRequestFailureLast + 1;
    QVERIFY(refused(past));
    past = {};
    past.queueLoadProblem = BinaryBridgeCodec::LastFmQueueLoadLast + 1;
    QVERIFY(refused(past));
    past = {};
    past.queueSaveFailed = 2;
    QVERIFY(refused(past));
    past = {};
    past.kind = BinaryBridgeCodec::LastFmStatusLast;
    QVERIFY(!refused(past));
}

void BridgeClientTest::lastFmStatusIsWordedForEachKind() {
    BridgeClient client;
    isolateBridgeClient(client);
    const auto status = [](quint8 kind, const QByteArray &text = {}) {
        LastFmStatusFields fields;
        fields.kind = kind;
        fields.text = text;
        return fields;
    };
    const auto failed = [](quint8 kind, quint8 failure, qint32 code, const QByteArray &text = {},
                           quint32 delayMs = 0) {
        LastFmStatusFields fields;
        fields.kind = kind;
        fields.failure = failure;
        fields.code = code;
        fields.text = text;
        fields.delayMs = delayMs;
        return fields;
    };
    using namespace BinaryBridgeCodec;

    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusNone)), QString());
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusNotConfigured)),
             QStringLiteral("Last.fm isn’t available in this build."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusNoPendingConnection)),
             QStringLiteral("There’s no connection to complete. Connect again."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionKeyMissing)),
             QStringLiteral("The keyring has no session key for this account. Reconnect to resume scrobbling."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionKeyUnreadable, "keyring locked")),
             QStringLiteral("Couldn’t read this account’s session key from the keyring: keyring locked"));
    // Without the keyring's reason, which would have named the account.
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionKeyUnreadable)),
             QStringLiteral("Couldn’t read this account’s session key from the keyring."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionKeyNotSaved, "no keyring")),
             QStringLiteral("Couldn’t save the session key in the keyring: no keyring"));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionKeyNotRemoved, "keyring locked")),
             QStringLiteral("Disconnected, but couldn’t remove the session key from the keyring: keyring locked"));
    LastFmStatusFields nowPlaying = status(LastFmStatusNowPlaying, "Artist");
    nowPlaying.title = "Title";
    QCOMPARE(wordedLastFmStatus(client, nowPlaying), QStringLiteral("Now playing: Artist – Title"));

    // Each failure of a request, as it is told.
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRequestFailed, LastFmRequestFailureUnreachable, 0,
                                               "timed out")),
             QStringLiteral("Couldn’t reach Last.fm: timed out"));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRequestFailed, LastFmRequestFailureHttpError, 1502)),
             QStringLiteral("Last.fm answered with HTTP error 1502"));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRequestFailed, LastFmRequestFailureApiError, 10,
                                               "Invalid API key")),
             QStringLiteral("Last.fm reported error 10: Invalid API key"));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRequestFailed, LastFmRequestFailureInvalidReply, 0)),
             QStringLiteral("Last.fm sent a reply that Ferrous couldn’t understand"));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRequestFailed, LastFmRequestFailureUnreadableReply,
                                               200, "connection closed")),
             QStringLiteral("Couldn’t read Last.fm’s reply (HTTP 200): connection closed"));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusScrobblesStayQueued, LastFmRequestFailureApiError, 6,
                                               "Invalid parameters")),
             QStringLiteral("Last.fm reported error 6: Invalid parameters. The scrobbles stay queued."));

    // The retry is in seconds below two minutes, and in minutes from them.
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRetrying, LastFmRequestFailureHttpError, 502, {},
                                               30000)),
             QStringLiteral("Last.fm answered with HTTP error 502; trying again in 30 seconds."));
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRetrying, LastFmRequestFailureUnreachable, 0,
                                               "timed out", 120000)),
             QStringLiteral("Couldn’t reach Last.fm: timed out; trying again in 2 minutes."));
    // Below a second, it still says one.
    QCOMPARE(wordedLastFmStatus(client, failed(LastFmStatusRetrying, LastFmRequestFailureInvalidReply, 0, {}, 5)),
             QStringLiteral("Last.fm sent a reply that Ferrous couldn’t understand; trying again in 1 second."));
    LastFmStatusFields dailyLimit = status(LastFmStatusDailyLimitReached);
    dailyLimit.delayMs = 60000;
    QCOMPARE(wordedLastFmStatus(client, dailyLimit),
             QStringLiteral("Last.fm’s daily scrobble limit is reached; trying again in 60 seconds."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusSessionExpired)),
             QStringLiteral("Last.fm no longer accepts this connection. Reconnect to resume scrobbling."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusScrobblesSent)),
             QStringLiteral("All scrobbles have been sent."));

    // The count, and Last.fm's reason, or its code without one.
    LastFmStatusFields ignored = status(LastFmStatusScrobblesIgnored, "Artist ignored");
    ignored.count = 1;
    ignored.code = 1;
    QCOMPARE(wordedLastFmStatus(client, ignored), QStringLiteral("Last.fm ignored 1 scrobble: Artist ignored"));
    ignored.count = 3;
    ignored.text.clear();
    QCOMPARE(wordedLastFmStatus(client, ignored), QStringLiteral("Last.fm ignored 3 scrobbles: ignore code 1"));

    // The backend's English sentence is never what shows: a text without
    // a kind that tells it shows nothing.
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusScrobblesSent, "Last.fm scrobble queue flushed.")),
             QStringLiteral("All scrobbles have been sent."));
    QCOMPARE(wordedLastFmStatus(client, status(LastFmStatusNone, "Last.fm scrobble queue flushed.")), QString());
}

void BridgeClientTest::lastFmQueueFileProblemsAreWordedBeforeTheStatus() {
    BridgeClient client;
    isolateBridgeClient(client);
    LastFmStatusFields status;
    status.kind = BinaryBridgeCodec::LastFmStatusScrobblesSent;
    status.queueLoadProblem = BinaryBridgeCodec::LastFmQueueLoadMovedAside;
    status.queueLoadPath = "/config/lastfm_queue.json.corrupt";
    QCOMPARE(wordedLastFmStatus(client, status),
             QStringLiteral("Saved scrobbles couldn’t be read; the file was kept as "
                            "/config/lastfm_queue.json.corrupt. All scrobbles have been sent."));

    status.kind = BinaryBridgeCodec::LastFmStatusNone;
    status.queueLoadProblem = BinaryBridgeCodec::LastFmQueueLoadUnreadable;
    status.queueLoadPath = "/config/lastfm_queue.json";
    status.queueLoadReason = "Is a directory (os error 21)";
    status.queueSaveFailed = 1;
    status.queueSavePath = "/config/lastfm_queue.json";
    status.queueSaveReason = "Permission denied (os error 13)";
    QCOMPARE(wordedLastFmStatus(client, status),
             QStringLiteral("Saved scrobbles in /config/lastfm_queue.json couldn’t be read (Is a directory (os "
                            "error 21)). New scrobbles are kept in memory only; Ferrous tries to save them again "
                            "when it quits. Scrobbles waiting to be sent couldn’t be saved to "
                            "/config/lastfm_queue.json (Permission denied (os error 13))."));

    // Once the file is saved again, its line goes.
    status.queueLoadProblem = BinaryBridgeCodec::LastFmQueueLoadNone;
    status.queueSaveFailed = 0;
    QCOMPARE(wordedLastFmStatus(client, status), QString());
}

void BridgeClientTest::queueColumnWidthsAreDecodedFromTheSettingsAndTheWindowLayout() {
    // Older backends end both sections earlier.
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionSettings, settingsSectionPayload({})),
                 &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.settings.present);
    QVERIFY(!decoded.settings.hasQueueColumnWidths);
    const QByteArray layout = BinaryBridgeCodec::encodeCommandWindowLayout({}).mid(
        BinaryBridgeCodec::kCommandHeaderBytes);
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout), &decoded,
                 &error),
             qPrintable(error));
    QVERIFY(decoded.hasWindowLayout);
    QCOMPARE(decoded.windowLayoutQueueColumns, BinaryBridgeCodec::QueueColumnWidths{});

    // Newer ones add the widths, laid out as the command that sets them;
    // the settings add the generation too.
    const QByteArray widths = BinaryBridgeCodec::encodeCommandQueueColumnWidths({170, 0, 76}, 0)
                                  .mid(BinaryBridgeCodec::kCommandHeaderBytes, 6);
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout + widths),
                 &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.windowLayoutQueueColumns, (BinaryBridgeCodec::QueueColumnWidths{170, 0, 76}));
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionSettings,
                                   settingsSectionPayload({300, 190, 0}, 12)),
                 &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.settings.hasQueueColumnWidths);
    QCOMPARE(decoded.settings.queueColumnWidths, (BinaryBridgeCodec::QueueColumnWidths{300, 190, 0}));
    QCOMPARE(decoded.settings.queueColumnWidthsGeneration, quint32(12));
    // Cut short, they are refused.
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout + widths.left(4)),
        &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionSettings,
                          settingsSectionPayload({300, 190, 0}).chopped(1)),
        &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionSettings,
                          settingsSectionPayload({300, 190, 0}).chopped(4)),
        &decoded, &error));

    // The window layout brings them before the window is shown.
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    QVariantMap atLayout;
    connect(&client, &BridgeClient::savedWindowLayoutRead, &client,
            [&]() { atLayout = client.queueColumnWidths(); });
    BinaryBridgeCodec::DecodedSnapshot startup;
    startup.hasWindowLayout = true;
    // Widths out of range are the defaults.
    startup.windowLayoutQueueColumns = {170, 9, 76};
    client.processBinarySnapshot(startup);
    const QVariantMap saved{{QStringLiteral("artist"), 170}, {QStringLiteral("length"), 76}};
    QCOMPARE(atLayout, saved);
    QCOMPARE(client.queueColumnWidths(), saved);

    // Widths the backend changed itself, as when it reads the settings
    // again, are taken while nothing the UI sent is waiting.
    QSignalSpy changed(&client, &BridgeClient::queueColumnWidthsChanged);
    client.processBinarySnapshot(columnWidthsSnapshot({0, 0, 0}, 0));
    QVERIFY(client.queueColumnWidths().isEmpty());
    QCOMPARE(changed.count(), 1);
}

void BridgeClientTest::queueColumnWidthsKeepTheNewestWhileAcksAreLate() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    const auto album = [&client]() {
        return client.queueColumnWidths().value(QStringLiteral("album")).toInt();
    };

    // Two drags before the backend has taken the first.
    client.setQueueColumnWidth(QStringLiteral("album"), 200);
    client.setQueueColumnWidth(QStringLiteral("album"), 250);
    QSignalSpy changed(&client, &BridgeClient::queueColumnWidthsChanged);
    // Snapshots from before either, and with the first only, leave 250.
    client.processBinarySnapshot(columnWidthsSnapshot({0, 0, 0}, 0));
    QCOMPARE(album(), 250);
    client.processBinarySnapshot(columnWidthsSnapshot({0, 200, 0}, 1));
    QCOMPARE(album(), 250);
    QCOMPARE(changed.count(), 0);

    // A third column's edit still carries 250, and so do later snapshots.
    client.setQueueColumnWidth(QStringLiteral("artist"), 180);
    QCOMPARE(sentColumnWidths(sent.last()).widths, (QList<quint16>{180, 250, 0}));
    client.processBinarySnapshot(columnWidthsSnapshot({0, 250, 0}, 2));
    QCOMPARE(album(), 250);
    QCOMPARE(client.queueColumnWidths().value(QStringLiteral("artist")).toInt(), 180);
    client.processBinarySnapshot(columnWidthsSnapshot({180, 250, 0}, 3));
    QCOMPARE(client.queueColumnWidths(),
             (QVariantMap{{QStringLiteral("artist"), 180}, {QStringLiteral("album"), 250}}));
    QCOMPARE(changed.count(), 1);

    // Once the backend has taken them, a change of its own is taken.
    client.processBinarySnapshot(columnWidthsSnapshot({0, 0, 90}, 3));
    QCOMPARE(client.queueColumnWidths(), (QVariantMap{{QStringLiteral("length"), 90}}));
    QCOMPARE(changed.count(), 2);
}

namespace {

// The keyboard shortcuts as CmdSetKeyboardShortcuts and the end of the
// settings section lay them out: a count, each id and its sequences, and
// the generation.
QByteArray keyboardShortcutsPayload(const QList<QPair<QByteArray, QByteArray>> &entries,
                                    quint32 generation) {
    QByteArray payload;
    QDataStream out(&payload, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out << quint32(entries.size());
    for (const auto &[id, sequences] : entries) {
        out << quint32(id.size());
        out.writeRawData(id.constData(), int(id.size()));
        out << quint32(sequences.size());
        out.writeRawData(sequences.constData(), int(sequences.size()));
    }
    out << generation;
    return payload;
}

// The settings section up to the volume requests taken, which the keyboard
// shortcuts follow.
QByteArray settingsSectionBeforeKeyboardShortcuts() {
    QByteArray payload = settingsSectionPayload({300, 190, 0}, 12);
    // The frequency cap, scrobble progress, title strip and stretch.
    payload.append(QByteArray(4, '\1'));
    payload.append(QByteArray(8, '\0'));
    return payload;
}

BinaryBridgeCodec::DecodedSnapshot keyboardShortcutsSnapshot(
    const BinaryBridgeCodec::KeyboardShortcuts &shortcuts, quint32 generation) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.hasKeyboardShortcuts = true;
    snapshot.settings.keyboardShortcuts = shortcuts;
    snapshot.settings.keyboardShortcutsGeneration = generation;
    return snapshot;
}

} // namespace

void BridgeClientTest::keyboardShortcutsAreSentAsTheBackendReadsThem() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    bool sending = true;
    client.m_sendCommandOverride = [&sent, &sending](const QByteArray &payload) {
        if (sending) {
            sent.push_back(payload);
        }
        return sending;
    };
    QSignalSpy changed(&client, &BridgeClient::keyboardShortcutsChanged);
    QVERIFY(client.keyboardShortcuts().isEmpty());

    // The whole set, in the order of the ids; a cleared action keeps an
    // empty entry.
    const QVariantMap shortcuts{{QStringLiteral("stop"), QString()},
                                {QStringLiteral("play_pause"), QStringLiteral("Media Play; Space")}};
    QVERIFY(client.setKeyboardShortcuts(shortcuts));
    QCOMPARE(client.keyboardShortcuts(), shortcuts);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(sent.size(), 1);
    const QByteArray expected =
        keyboardShortcutsPayload({{"play_pause", "Media Play; Space"}, {"stop", ""}}, 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()),
             quint16(BinaryBridgeCodec::CmdSetKeyboardShortcuts));
    QCOMPARE(qFromLittleEndian<quint32>(sent[0].constData() + 2), quint32(expected.size()));
    QCOMPARE(sent[0].mid(BinaryBridgeCodec::kCommandHeaderBytes), expected);

    // The same set again sends nothing.
    QVERIFY(client.setKeyboardShortcuts(shortcuts));
    QCOMPARE(sent.size(), 1);

    // At the bounds, and past them: nothing is sent or changed.
    const QString longestId(BinaryBridgeCodec::kMaxKeyboardShortcutIdBytes, u'a');
    const QString longest(BinaryBridgeCodec::kMaxKeyboardShortcutSequencesBytes, u'A');
    QVERIFY(client.setKeyboardShortcuts({{longestId, longest}}));
    QCOMPARE(sent.size(), 2);
    QCOMPARE(sent[1].mid(BinaryBridgeCodec::kCommandHeaderBytes),
             keyboardShortcutsPayload({{longestId.toUtf8(), longest.toUtf8()}}, 2));
    const QList<QVariantMap> refused{
        {{longestId + u'a', QString()}},
        {{QStringLiteral("stop"), longest + u'A'}},
        // Two bytes each in UTF-8.
        {{QStringLiteral("stop"), QString(BinaryBridgeCodec::kMaxKeyboardShortcutSequencesBytes / 2 + 1, u'\u00e4')}},
        {{QStringLiteral("Stop"), QString()}},
        {{QString(), QString()}},
        {{QStringLiteral("stop"), QStringLiteral("Ctrl+A\nnext=Ctrl+B")}},
        {{QStringLiteral("stop"), QStringLiteral(" Space")}},
    };
    for (const QVariantMap &bad : refused) {
        QVERIFY2(!client.setKeyboardShortcuts(bad), qPrintable(bad.firstKey()));
    }
    QVariantMap most;
    for (int index = 0; index < BinaryBridgeCodec::kMaxKeyboardShortcutEntries; ++index) {
        most.insert(QStringLiteral("a%1").arg(index), QString());
    }
    QVERIFY(client.setKeyboardShortcuts(most));
    QCOMPARE(sent.size(), 3);
    most.insert(QStringLiteral("one_more"), QString());
    QVERIFY(!client.setKeyboardShortcuts(most));
    QCOMPARE(sent.size(), 3);
    QCOMPARE(client.keyboardShortcuts().size(), BinaryBridgeCodec::kMaxKeyboardShortcutEntries);

    // Shortcuts that could not be sent are not taken, and use no
    // generation, so the backend's next answer is still taken.
    sending = false;
    QVERIFY(!client.setKeyboardShortcuts(shortcuts));
    QCOMPARE(client.keyboardShortcuts().size(), BinaryBridgeCodec::kMaxKeyboardShortcutEntries);
    sending = true;
    QVERIFY(client.setKeyboardShortcuts({}));
    QVERIFY(client.keyboardShortcuts().isEmpty());
    QCOMPARE(qFromLittleEndian<quint32>(sent.last().constData() + sent.last().size() - 4), quint32(4));
}

// The ReplayGain settings as the settings section ends with them, after the
// keyboard shortcuts.
QByteArray replayGainSettingsPayload(quint8 mode, float preampDb, float untaggedDb, bool showInStatusBar) {
    QByteArray payload = settingsSectionBeforeKeyboardShortcuts() + keyboardShortcutsPayload({}, 0);
    QDataStream out(&payload, QIODevice::Append);
    out.setByteOrder(QDataStream::LittleEndian);
    out.setFloatingPointPrecision(QDataStream::SinglePrecision);
    out << mode << preampDb << untaggedDb << quint8(showInStatusBar ? 1 : 0);
    return payload;
}

void BridgeClientTest::audioOutputPreferenceAndDevicesReachTheDialog() {
    BridgeClient client;
    isolateBridgeClient(client);
    QByteArray sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &command) {
        sent = command;
        return true;
    };
    client.setAudioOutput(QStringLiteral("usb.1"), QStringLiteral("DAC"), false);
    QCOMPARE(qFromLittleEndian<quint16>(sent.constData()), quint16(91));
    const QByteArray output = sent.mid(BinaryBridgeCodec::kCommandHeaderBytes);
    QCOMPARE(output, QByteArray::fromHex("050000007573622e310300000044414300"));
    QVERIFY(BinaryBridgeCodec::encodeCommandAudioOutput(QString(1025, u'a'), QStringLiteral("DAC"), true).isEmpty());

    const QByteArray settings = replayGainSettingsPayload(0, 0, 0, true)
        + QByteArray::fromHex("0100") + output + QByteArray::fromHex("01000000") + output.chopped(1);
    const auto decode = [](const QByteArray &payload, BinaryBridgeCodec::DecodedSnapshot *snapshot) {
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload), snapshot, &error);
    };
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    QVERIFY(decode(settings, &snapshot));
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.audioOutputId(), QStringLiteral("usb.1"));
    QCOMPARE(client.audioOutputName(), QStringLiteral("DAC"));
    QVERIFY(!client.pauseOnOutputDisconnect());
    QCOMPARE(client.audioDevices().size(), 1);
    QCOMPARE(client.audioDevices().first().toMap().value(QStringLiteral("id")), QStringLiteral("usb.1"));
    // The frequency legend flag follows the variable-length device list.
    // Earlier snapshots omit it and retain the original visible legend.
    QVERIFY(client.showFrequencyLegend());
    QVERIFY(decode(settings + char(0), &snapshot));
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.showFrequencyLegend());
    client.setShowFrequencyLegend(true);
    QCOMPARE(qFromLittleEndian<quint16>(sent.constData()), quint16(93));
    QCOMPARE(sent.mid(BinaryBridgeCodec::kCommandHeaderBytes), QByteArray(1, char(1)));
    QVERIFY(!decode(settings.chopped(1), &snapshot));
    QVERIFY(!decode(settings + 'x', &snapshot));
    client.setAudioOutput({}, {}, true);
    QCOMPARE(sent.mid(BinaryBridgeCodec::kCommandHeaderBytes), QByteArray::fromHex("000000000000000001"));
}

void BridgeClientTest::replayGainSettingsAreSentAndDecodedAsTheBackendHasThem() {
    const auto decode = [](const QByteArray &payload, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload), decoded, &error);
    };
    // Older backends end the section with the shortcuts: ReplayGain is off
    // and would show in the status bar.
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(settingsSectionBeforeKeyboardShortcuts() + keyboardShortcutsPayload({}, 0), &decoded));
    QVERIFY(!decoded.settings.hasReplayGain);
    QCOMPARE(decoded.settings.replayGainMode, int(BinaryBridgeCodec::ReplayGainOff));
    QVERIFY(decoded.settings.showReplayGainInStatusBar);
    for (const quint8 mode : {quint8(0), quint8(1), quint8(2), quint8(3)}) {
        for (const bool show : {false, true}) {
            decoded = {};
            QVERIFY(decode(replayGainSettingsPayload(mode, -2.5f, 6.0f, show), &decoded));
            QVERIFY(decoded.settings.hasReplayGain);
            QCOMPARE(decoded.settings.replayGainMode, int(mode));
            QCOMPARE(decoded.settings.replayGainPreampDb, -2.5f);
            QCOMPARE(decoded.settings.replayGainUntaggedDb, 6.0f);
            QCOMPARE(decoded.settings.showReplayGainInStatusBar, show);
        }
    }
    QCOMPARE(quint8(BinaryBridgeCodec::ReplayGainAuto), quint8(3));
    QVERIFY(!decode(replayGainSettingsPayload(4, 0.0f, 0.0f, true), &decoded));
    QVERIFY(!decode(replayGainSettingsPayload(1, std::numeric_limits<float>::quiet_NaN(), 0.0f, true),
                    &decoded));
    QVERIFY(!decode(replayGainSettingsPayload(1, 0.0f, 0.0f, true).chopped(1), &decoded));

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QCOMPARE(quint16(BinaryBridgeCodec::CmdSetReplayGain), quint16(81));
    QCOMPARE(quint16(BinaryBridgeCodec::CmdSetShowReplayGainInStatusBar), quint16(82));
    // Each setter sends the three settings, with the one it changed: in
    // the settings' range and 0.5 dB steps.
    const auto sentSettings = [&sent]() {
        const QByteArray &command = sent.last();
        const char *payload = command.constData() + BinaryBridgeCodec::kCommandHeaderBytes;
        float preamp = 0.0f;
        float untagged = 0.0f;
        const quint32 preampBits = qFromLittleEndian<quint32>(payload + 1);
        const quint32 untaggedBits = qFromLittleEndian<quint32>(payload + 5);
        std::memcpy(&preamp, &preampBits, sizeof(preamp));
        std::memcpy(&untagged, &untaggedBits, sizeof(untagged));
        return std::tuple<quint16, int, float, float>(qFromLittleEndian<quint16>(command.constData()),
            command.size(), preamp, untagged);
    };
    QCOMPARE(client.replayGainMode(), int(BinaryBridgeCodec::ReplayGainOff));
    client.setReplayGainMode(BinaryBridgeCodec::ReplayGainAlbum);
    QCOMPARE(client.replayGainMode(), int(BinaryBridgeCodec::ReplayGainAlbum));
    QCOMPARE(sentSettings(), std::make_tuple(quint16(81), BinaryBridgeCodec::kCommandHeaderBytes + 9, 0.0f, 0.0f));
    QCOMPARE(sent.last().at(BinaryBridgeCodec::kCommandHeaderBytes), char(BinaryBridgeCodec::ReplayGainAlbum));
    client.setReplayGainPreampDb(-2.3);
    QCOMPARE(client.replayGainPreampDb(), -2.5);
    QCOMPARE(std::get<2>(sentSettings()), -2.5f);
    client.setReplayGainUntaggedDb(40.0);
    QCOMPARE(client.replayGainUntaggedDb(), 15.0);
    QCOMPARE(sentSettings(), std::make_tuple(quint16(81), BinaryBridgeCodec::kCommandHeaderBytes + 9, -2.5f, 15.0f));
    QCOMPARE(sent.last().at(BinaryBridgeCodec::kCommandHeaderBytes), char(BinaryBridgeCodec::ReplayGainAlbum));
    // Auto is the last mode.
    client.setReplayGainMode(BinaryBridgeCodec::ReplayGainAuto);
    QCOMPARE(client.replayGainMode(), int(BinaryBridgeCodec::ReplayGainAuto));
    QCOMPARE(sent.last().at(BinaryBridgeCodec::kCommandHeaderBytes), char(3));
    client.setReplayGainMode(9);
    QCOMPARE(client.replayGainMode(), int(BinaryBridgeCodec::ReplayGainAuto));
    client.setReplayGainMode(BinaryBridgeCodec::ReplayGainAlbum);
    QVERIFY(client.showReplayGainInStatusBar());
    client.setShowReplayGainInStatusBar(false);
    QVERIFY(!client.showReplayGainInStatusBar());
    QCOMPARE(qFromLittleEndian<quint16>(sent.last().constData()), quint16(82));
    QCOMPARE(sent.last().size(), BinaryBridgeCodec::kCommandHeaderBytes + 1);
    QCOMPARE(sent.last().at(BinaryBridgeCodec::kCommandHeaderBytes), char(0));

    // The backend's values win.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.hasReplayGain = true;
    snapshot.settings.replayGainMode = BinaryBridgeCodec::ReplayGainTrack;
    snapshot.settings.replayGainPreampDb = 1.0f;
    snapshot.settings.replayGainUntaggedDb = -4.0f;
    snapshot.settings.showReplayGainInStatusBar = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainMode(), int(BinaryBridgeCodec::ReplayGainTrack));
    QCOMPARE(client.replayGainPreampDb(), 1.0);
    QCOMPARE(client.replayGainUntaggedDb(), -4.0);
    QVERIFY(client.showReplayGainInStatusBar());
}

// Whether a track too short to scrobble shows as now playing follows
// ReplayGain's settings; an older backend's section ends before it, and it
// is on, as for a new install. The client sends a change at once, as
// command 87, and takes the backend's value.
void BridgeClientTest::lastFmNowPlayingShortTracksIsSentAndEndsTheSettingsSection() {
    const auto decode = [](const QByteArray &payload, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload), decoded, &error);
    };
    const QByteArray older = replayGainSettingsPayload(2, -2.5f, 6.0f, false);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(older, &decoded));
    QVERIFY(decoded.settings.lastFmNowPlayingShortTracks);
    for (const bool send : {false, true}) {
        decoded = {};
        QVERIFY(decode(older + QByteArray(1, send ? '\1' : '\0'), &decoded));
        QCOMPARE(decoded.settings.lastFmNowPlayingShortTracks, send);
        // The settings before it keep theirs.
        QCOMPARE(decoded.settings.replayGainMode, int(BinaryBridgeCodec::ReplayGainAlbum));
        QVERIFY(!decoded.settings.showReplayGainInStatusBar);
    }
    // Only whether a scrobble is sent once its play ends follows it.
    QVERIFY(!decode(older + QByteArray(3, '\1'), &decoded));

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QCOMPARE(quint16(BinaryBridgeCodec::CmdSetLastFmNowPlayingShortTracks), quint16(87));
    QVERIFY(client.lastFmNowPlayingShortTracks());
    QCOMPARE(client.settingDefaults().value(QStringLiteral("lastFmNowPlayingShortTracks")), QVariant(true));
    client.setLastFmNowPlayingShortTracks(false);
    QVERIFY(!client.lastFmNowPlayingShortTracks());
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0].size(), BinaryBridgeCodec::kCommandHeaderBytes + 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(87));
    QCOMPARE(sent[0].at(BinaryBridgeCodec::kCommandHeaderBytes), char(0));

    // The backend's value wins.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.lastFmNowPlayingShortTracks = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.lastFmNowPlayingShortTracks());
}

// Whether a scrobble is sent once its play ends ends the settings section,
// after whether short tracks show as now playing; an older backend's
// section ends before it, and it is off, as for a new install: sent as
// soon as the play qualifies. The client sends a change at once, as command
// 88, and takes the backend's value (#988).
void BridgeClientTest::lastFmSendScrobblesAtPlayEndIsSentAndEndsTheSettingsSection() {
    const auto decode = [](const QByteArray &payload, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload), decoded, &error);
    };
    // Short tracks left out of now playing, so that each byte reads apart.
    const QByteArray older = replayGainSettingsPayload(2, -2.5f, 6.0f, false) + QByteArray(1, '\0');
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(older, &decoded));
    QVERIFY(!decoded.settings.lastFmSendScrobblesAtPlayEnd);
    for (const bool atEnd : {false, true}) {
        decoded = {};
        QVERIFY(decode(older + QByteArray(1, atEnd ? '\1' : '\0'), &decoded));
        QCOMPARE(decoded.settings.lastFmSendScrobblesAtPlayEnd, atEnd);
        // The setting before it keeps its own.
        QVERIFY(!decoded.settings.lastFmNowPlayingShortTracks);
    }
    // Nothing follows it.
    QVERIFY(!decode(older + QByteArray(2, '\1'), &decoded));

    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QCOMPARE(quint16(BinaryBridgeCodec::CmdSetLastFmSendScrobblesAtPlayEnd), quint16(88));
    QVERIFY(!client.lastFmSendScrobblesAtPlayEnd());
    QCOMPARE(client.settingDefaults().value(QStringLiteral("lastFmSendScrobblesAtPlayEnd")), QVariant(false));
    client.setLastFmSendScrobblesAtPlayEnd(true);
    QVERIFY(client.lastFmSendScrobblesAtPlayEnd());
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0].size(), BinaryBridgeCodec::kCommandHeaderBytes + 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(88));
    QCOMPARE(sent[0].at(BinaryBridgeCodec::kCommandHeaderBytes), char(1));

    // The backend's value wins.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.lastFmSendScrobblesAtPlayEnd = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.lastFmSendScrobblesAtPlayEnd());
}

void BridgeClientTest::videoSoundtrackUsesTheCurrentPlayToken() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/clip.mkv");
    snapshot.playback.trackToken = 25;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.audioTracks = {
        QVariantMap{{QStringLiteral("language"), QStringLiteral("en")}},
        QVariantMap{{QStringLiteral("language"), QStringLiteral("fi")}}};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.audioTracks().size(), 2);
    client.selectAudioTrack(3);
    QVERIFY(sent.isEmpty());
    client.selectAudioTrack(2);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(94));
    const auto *payload = sent[0].constData() + BinaryBridgeCodec::kCommandHeaderBytes;
    QCOMPARE(qFromLittleEndian<quint64>(payload), quint64(25));
    QCOMPARE(qFromLittleEndian<quint32>(payload + 8), quint32(2));
    snapshot.playback.audioTrack = 2;
    snapshot.playback.trackToken = 26;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.audioTrack(), quint32(2));
    snapshot.playback.currentPath = QStringLiteral("/music/song.ogg");
    snapshot.playback.trackToken = 27;
    snapshot.playback.audioTrack = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.audioTracks().isEmpty());
    QCOMPARE(client.audioTrack(), quint32(0));
}

void BridgeClientTest::appliedReplayGainIsShownForTheCurrentTrackOnly() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/a.flac");
    snapshot.playback.trackToken = 7;
    snapshot.playback.replayGainSource = BinaryBridgeCodec::ReplayGainSourceAlbum;
    snapshot.playback.replayGainDb = -6.5f;
    snapshot.playback.replayGainPreampDb = 2.0f;
    snapshot.playback.replayGainAppliedDb = -4.5f;
    snapshot.playback.replayGainPeakLimited = true;
    snapshot.playback.replayGainTrackToken = 7;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainSource(), int(BinaryBridgeCodec::ReplayGainSourceAlbum));
    QCOMPARE(client.replayGainSourceDb(), -6.5);
    QCOMPARE(client.replayGainAppliedPreampDb(), 2.0);
    QCOMPARE(client.replayGainAppliedDb(), -4.5);
    QVERIFY(client.replayGainPeakLimited());
    QCOMPARE(client.replayGainAuto(), int(BinaryBridgeCodec::ReplayGainChoiceNone));
    // Auto's choice alone is a change.
    snapshot.playback.replayGainAuto = BinaryBridgeCodec::ReplayGainChoiceAlbum;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainAuto(), int(BinaryBridgeCodec::ReplayGainChoiceAlbum));

    // The next track has none of its own yet: the previous one's is not it.
    snapshot.playback.currentPath = QStringLiteral("/music/b.flac");
    snapshot.playback.trackToken = 8;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainSource(), int(BinaryBridgeCodec::ReplayGainSourceNone));
    QCOMPARE(client.replayGainAppliedDb(), 0.0);
    QVERIFY(!client.replayGainPeakLimited());
    QCOMPARE(client.replayGainAuto(), int(BinaryBridgeCodec::ReplayGainChoiceNone));

    snapshot.playback.replayGainTrackToken = 8;
    snapshot.playback.replayGainSource = BinaryBridgeCodec::ReplayGainSourceUntagged;
    snapshot.playback.replayGainPeakLimited = false;
    snapshot.playback.replayGainAuto = BinaryBridgeCodec::ReplayGainChoiceTrack;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainSource(), int(BinaryBridgeCodec::ReplayGainSourceUntagged));
    QCOMPARE(client.replayGainAuto(), int(BinaryBridgeCodec::ReplayGainChoiceTrack));

    // Off, or not yet playing: none.
    snapshot.playback.replayGainSource = BinaryBridgeCodec::ReplayGainSourceNone;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.replayGainSource(), int(BinaryBridgeCodec::ReplayGainSourceNone));
    QCOMPARE(client.replayGainAuto(), int(BinaryBridgeCodec::ReplayGainChoiceNone));
}

void BridgeClientTest::keyboardShortcutsAreDecodedFromTheSettingsWithinTheirBounds() {
    const QByteArray before = settingsSectionBeforeKeyboardShortcuts();
    const auto decode = [](const QByteArray &payload, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(
            packetWithSection(BinaryBridgeCodec::SectionSettings, payload), decoded, &error);
    };
    // Older backends end the section before them.
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(before, &decoded));
    QVERIFY(decoded.settings.hasVolumeRequestsTaken);
    QVERIFY(!decoded.settings.hasKeyboardShortcuts);

    decoded = {};
    QVERIFY(decode(before + keyboardShortcutsPayload({{"stop", ""}, {"play_pause", "Media Play; Space"}}, 5),
                   &decoded));
    QVERIFY(decoded.settings.hasKeyboardShortcuts);
    QCOMPARE(decoded.settings.keyboardShortcuts,
             (BinaryBridgeCodec::KeyboardShortcuts{{QStringLiteral("play_pause"), QStringLiteral("Media Play; Space")},
                                                   {QStringLiteral("stop"), QString()}}));
    QCOMPARE(decoded.settings.keyboardShortcutsGeneration, quint32(5));
    decoded = {};
    QVERIFY(decode(before + keyboardShortcutsPayload({}, 0), &decoded));
    QVERIFY(decoded.settings.hasKeyboardShortcuts);
    QVERIFY(decoded.settings.keyboardShortcuts.isEmpty());

    // At the bounds, and past them.
    const QByteArray longestId(BinaryBridgeCodec::kMaxKeyboardShortcutIdBytes, 'a');
    const QByteArray longest(BinaryBridgeCodec::kMaxKeyboardShortcutSequencesBytes, 'A');
    QVERIFY(decode(before + keyboardShortcutsPayload({{longestId, longest}}, 1), &decoded));
    QCOMPARE(decoded.settings.keyboardShortcuts.value(QString::fromLatin1(longestId)), QString::fromLatin1(longest));
    for (const QPair<QByteArray, QByteArray> &bad : QList<QPair<QByteArray, QByteArray>>{
             {longestId + 'a', ""}, {"stop", longest + 'A'}, {"Stop", ""}, {"", ""},
             {"stop", "Ctrl+A\tB"}, {"stop", "Space "}}) {
        QVERIFY2(!decode(before + keyboardShortcutsPayload({bad}, 1), &decoded), bad.first.constData());
    }
    QList<QPair<QByteArray, QByteArray>> most;
    for (int index = 0; index < BinaryBridgeCodec::kMaxKeyboardShortcutEntries; ++index) {
        most.push_back({QByteArray("a") + QByteArray::number(index), ""});
    }
    QVERIFY(decode(before + keyboardShortcutsPayload(most, 1), &decoded));
    QCOMPARE(decoded.settings.keyboardShortcuts.size(), BinaryBridgeCodec::kMaxKeyboardShortcutEntries);
    most.push_back({"one_more", ""});
    QVERIFY(!decode(before + keyboardShortcutsPayload(most, 1), &decoded));
    // Cut short, or followed by more, it is no section.
    const QByteArray tail = keyboardShortcutsPayload({{"stop", ""}}, 1);
    QVERIFY(!decode(before + tail.chopped(1), &decoded));
    QVERIFY(!decode(before + tail.left(2), &decoded));
    QVERIFY(!decode(before + tail + '\0', &decoded));
    // A count the section cannot hold.
    QByteArray count(4, '\0');
    qToLittleEndian<quint32>(quint32(BinaryBridgeCodec::kMaxKeyboardShortcutEntries), count.data());
    QVERIFY(!decode(before + count + QByteArray(4, '\0'), &decoded));

    // The window layout brings them, without a generation, before the
    // window is shown, so no default the user changed works meanwhile.
    const QByteArray layout = BinaryBridgeCodec::encodeCommandWindowLayout({}).mid(
        BinaryBridgeCodec::kCommandHeaderBytes);
    const QByteArray widths = BinaryBridgeCodec::encodeCommandQueueColumnWidths({170, 0, 76}, 0)
                                  .mid(BinaryBridgeCodec::kCommandHeaderBytes, 6);
    const QByteArray saved = keyboardShortcutsPayload({{"stop", ""}, {"find", "Ctrl+K"}}, 0).chopped(4);
    QString error;
    BinaryBridgeCodec::DecodedSnapshot startup;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout + widths + saved),
                 &startup, &error),
             qPrintable(error));
    QCOMPARE(startup.windowLayoutKeyboardShortcuts,
             (BinaryBridgeCodec::KeyboardShortcuts{{QStringLiteral("find"), QStringLiteral("Ctrl+K")},
                                                   {QStringLiteral("stop"), QString()}}));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout + widths + saved.chopped(1)),
        &decoded, &error));
    BinaryBridgeCodec::DecodedSnapshot older;
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionWindowLayout, layout + widths), &older, &error));
    QVERIFY(older.windowLayoutKeyboardShortcuts.isEmpty());

    BridgeClient client;
    isolateBridgeClient(client);
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    QVariantMap atLayout;
    connect(&client, &BridgeClient::savedWindowLayoutRead, &client,
            [&]() { atLayout = client.keyboardShortcuts(); });
    client.processBinarySnapshot(startup);
    const QVariantMap expected{{QStringLiteral("find"), QStringLiteral("Ctrl+K")}, {QStringLiteral("stop"), QString()}};
    QCOMPARE(atLayout, expected);
    QCOMPARE(client.keyboardShortcuts(), expected);
}

void BridgeClientTest::keyboardShortcutsKeepTheNewestWhileAcksAreLate() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    const BinaryBridgeCodec::KeyboardShortcuts saved{{QStringLiteral("find"), QStringLiteral("Ctrl+K")}};
    QSignalSpy changed(&client, &BridgeClient::keyboardShortcutsChanged);

    // What the settings had, before the UI sent any.
    client.processBinarySnapshot(keyboardShortcutsSnapshot(saved, 0));
    QCOMPARE(client.keyboardShortcuts(), (QVariantMap{{QStringLiteral("find"), QStringLiteral("Ctrl+K")}}));
    QCOMPARE(changed.count(), 1);
    // A snapshot without them, as an older backend's, changes nothing.
    BinaryBridgeCodec::DecodedSnapshot older;
    older.settings.present = true;
    client.processBinarySnapshot(older);
    QCOMPARE(changed.count(), 1);

    // Two edits before the backend has taken the first: snapshots from
    // before either, and with the first only, leave the second.
    QVERIFY(client.setKeyboardShortcuts({{QStringLiteral("stop"), QString()}}));
    const QVariantMap second{{QStringLiteral("stop"), QString()}, {QStringLiteral("next"), QStringLiteral("Ctrl+N")}};
    QVERIFY(client.setKeyboardShortcuts(second));
    QCOMPARE(changed.count(), 3);
    client.processBinarySnapshot(keyboardShortcutsSnapshot(saved, 0));
    client.processBinarySnapshot(keyboardShortcutsSnapshot({{QStringLiteral("stop"), QString()}}, 1));
    QCOMPARE(client.keyboardShortcuts(), second);
    QCOMPARE(changed.count(), 3);
    // The backend's answer to the second, as the client has it.
    client.processBinarySnapshot(keyboardShortcutsSnapshot(
        {{QStringLiteral("stop"), QString()}, {QStringLiteral("next"), QStringLiteral("Ctrl+N")}}, 2));
    QCOMPARE(client.keyboardShortcuts(), second);
    QCOMPARE(changed.count(), 3);

    // Once it has taken them, a change of its own is taken, as when it
    // reads the settings again.
    client.processBinarySnapshot(keyboardShortcutsSnapshot({}, 2));
    QVERIFY(client.keyboardShortcuts().isEmpty());
    QCOMPARE(changed.count(), 4);
}

namespace {
std::atomic<int> processWarnings{0};
QtMessageHandler handlerBeforeProcessWarnings = nullptr;

void countProcessWarnings(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    if (message.contains(QLatin1String("QProcess"))) {
        processWarnings.fetch_add(1);
    }
    if (handlerBeforeProcessWarnings != nullptr) {
        handlerBeforeProcessWarnings(type, context, message);
    }
}
} // namespace

void BridgeClientTest::aQueryOverItsTimeIsStoppedWithoutAWarning() {
    // The file manager's name comes from a query to xdg-mime. One that a
    // loaded machine kept over its time was destroyed running, which
    // warns; it is killed and waited for instead.
    processWarnings = 0;
    handlerBeforeProcessWarnings = qInstallMessageHandler(countProcessWarnings);
    const QString slow = BridgeClient::runQuery(
        QStringLiteral("sleep"), {QStringLiteral("30")}, 50);
    const QString missing = BridgeClient::runQuery(
        QStringLiteral("ferrous-no-such-program"), {}, 1000);
    qInstallMessageHandler(handlerBeforeProcessWarnings);
    handlerBeforeProcessWarnings = nullptr;
    QCOMPARE(slow, QString());
    QCOMPARE(missing, QString());
    QCOMPARE(processWarnings.load(), 0);
    // One that answers gives its answer, trimmed.
    QCOMPARE(BridgeClient::runQuery(QStringLiteral("echo"),
                 {QStringLiteral("org.kde.dolphin.desktop")}, 30'000),
        QStringLiteral("org.kde.dolphin.desktop"));
}

void BridgeClientTest::gstreamerKeepsItsRegistryOutOfTheTestsDirectories() {
    // A bridge's playback initializes GStreamer, which writes its registry
    // into the cache directory, and took seconds to rebuild it on a busy
    // machine: it was still writing it into the test's own directory when
    // the test removed that. See keepGStreamerRegistryIn().
    const QString registry = qEnvironmentVariable("GST_REGISTRY");
    const QString cache = qEnvironmentVariable("XDG_CACHE_HOME");
    QVERIFY(!registry.isEmpty());
    QVERIFY(!cache.isEmpty());
    QVERIFY(!registry.startsWith(QDir(cache).absolutePath() + QLatin1Char('/')));
    // Run by CTest, in the build's one registry for its tests.
    const QString shared = qEnvironmentVariable("FERROUS_TEST_GSTREAMER_REGISTRY");
    if (!shared.isEmpty()) {
        QCOMPARE(registry, shared);
    }
    {
        BridgeClient client;
        // As long as a rebuild may take a loaded machine.
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(registry), 60000);
    }
    QVERIFY(!QFileInfo::exists(QDir(cache).filePath(QStringLiteral("gstreamer-1.0"))));
}

void BridgeClientTest::libraryViewStateKeepsOffsetsIntoTallRows() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };

    // Rows follow the font size, so the view's top can be well over 24
    // pixels into the row at it.
    client.setLibraryViewState(QStringLiteral("sel"), QStringLiteral("anchor"), 40.0);
    client.setLibraryViewState(QStringLiteral("sel"), QStringLiteral("anchor"), -40.0);
    client.setLibraryViewState(QStringLiteral("sel"), QStringLiteral("anchor"), 1e9);
    QCOMPARE(sent.size(), 3);
    const float expected[] = {40.0F, -40.0F, 4096.0F};
    for (int i = 0; i < sent.size(); ++i) {
        QCOMPARE(sent[i], BinaryBridgeCodec::encodeCommandLibraryViewState(
            BinaryBridgeCodec::CmdSetLibraryViewState,
            QStringLiteral("sel"),
            QStringLiteral("anchor"),
            expected[i]));
    }
}

void BridgeClientTest::pathListsFarBeyond64KiBAreSentWholeInOneCommand() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    // Reverse order, so a sort anywhere on the way would show.
    QStringList paths;
    for (int i = 4999; i >= 0; --i) {
        paths.push_back(QStringLiteral("/fixture/Ärtist %1/トラック – %1.flac")
                            .arg(i, 4, 10, QLatin1Char('0')));
    }

    // Opening files from outside the app, dropping them, and saving tags.
    client.replaceWithPaths(paths);
    client.appendPaths(paths);
    client.refreshEditedPaths(paths);

    QVERIFY(errors.isEmpty());
    QCOMPARE(sent.size(), 3);
    const quint16 expectedIds[] = {
        BinaryBridgeCodec::CmdReplaceAlbum,
        BinaryBridgeCodec::CmdAppendAlbum,
        BinaryBridgeCodec::CmdRefreshEditedPaths,
    };
    for (int i = 0; i < sent.size(); ++i) {
        QVERIFY(sent[i].size() > 3 * 65535);
        quint16 cmdId = 0;
        QStringList decoded;
        QVERIFY(decodePathListCommand(sent[i], &cmdId, &decoded));
        QCOMPARE(cmdId, expectedIds[i]);
        QCOMPARE(decoded.size(), 5000);
        QCOMPARE(decoded, paths);
    }
}

void BridgeClientTest::thousandsOfAppendedPathsReachTheBackendInOrder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (int i = 4999; i >= 0; --i) {
        const QString path = base
            + QStringLiteral("/%1 – Ärtist トラック.flac").arg(i, 4, 10, QLatin1Char('0'));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(path);
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);

    // Appending starts no playback, so the real backend can take the list.
    // CTest runs these tests with a fake audio output (ui/CMakeLists.txt),
    // so the bridge reports no missing audio device here.
    // The queue an earlier test left behind is cleared first; commands
    // apply in order.
    bridge.clearQueue();
    bridge.appendPaths(paths);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 5000, 30000);
    for (int i = 0; i < paths.size(); ++i) {
        QCOMPARE(bridge.queuePathAt(i), paths[i]);
    }
    // Recent Issues finds a file's row by its path.
    QCOMPARE(bridge.queueIndexOfPath(paths[4321]), 4321);
    QVERIFY(bridge.queueContainsPath(paths[4321]));
    QVERIFY(!bridge.queueContainsPath(base + QStringLiteral("/missing.flac")));
    QCOMPARE(bridge.queueIndexOfPath(base + QStringLiteral("/missing.flac")), -1);
    QCOMPARE(bridge.queueIndexOfPath(QString()), -1);
    // A later edit cannot change the snapshot the save command captured.
    const QString playlist = dir.filePath(QStringLiteral("large.m3u8"));
    bridge.saveQueueAsPlaylist(QUrl::fromLocalFile(playlist));
    bridge.clearQueue();
    QTRY_VERIFY_WITH_TIMEOUT(!bridge.savingPlaylist(), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    QFile saved(playlist);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const auto lines = QString::fromUtf8(saved.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), paths.size() + 1);
    for (int i = 0; i < paths.size(); ++i) {
        QCOMPARE(lines[i + 1], QFileInfo(paths[i]).fileName());
    }
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));
    isolateBridgeClient(bridge);
}

void BridgeClientTest::commandsOverTheBoundAreRefusedVisibly() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    // About 10 MiB of paths, over the 8 MiB bound.
    QStringList paths;
    for (int i = 0; i < 2500; ++i) {
        paths.push_back(QStringLiteral("/fixture/%1/%2.flac").arg(QString(4000, QLatin1Char('d'))).arg(i));
    }

    client.replaceWithPaths(paths);
    QCOMPARE(errors.size(), 1);
    QString message = errors.takeFirst().first().toString();
    // Counts are written as the locale writes numbers.
    QVERIFY2(message.contains(QLocale().toString(2500) + QStringLiteral(" files")), qPrintable(message));
    QVERIFY2(message.contains(QStringLiteral("8 MiB")), qPrintable(message));
    QVERIFY2(message.contains(QStringLiteral("queue was not changed")), qPrintable(message));
    client.appendPaths(paths);
    QCOMPARE(errors.size(), 1);
    message = errors.takeFirst().first().toString();
    QVERIFY2(message.contains(QStringLiteral("queue was not changed")), qPrintable(message));
    client.refreshEditedPaths(paths);
    QCOMPARE(errors.size(), 1);
    message = errors.takeFirst().first().toString();
    QVERIFY2(message.contains(QStringLiteral("Rescan the library")), qPrintable(message));
    QVERIFY(sent.isEmpty());

    // A string over the bound is refused whole, never cut, and a refused
    // command fails and says why.
    const qsizetype maxString = BinaryBridgeCodec::kMaxCommandPayloadBytes - 4;
    QVERIFY(BinaryBridgeCodec::encodeCommandString(
                BinaryBridgeCodec::CmdPlayTrack, QString(maxString + 1, QLatin1Char('x')))
                .isEmpty());
    QVERIFY(!client.sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdPlayTrack, QString(maxString + 1, QLatin1Char('x')))));
    QCOMPARE(errors.size(), 1);
    message = errors.takeFirst().first().toString();
    QVERIFY2(message.contains(QStringLiteral("8 MiB")), qPrintable(message));
    QVERIFY(sent.isEmpty());

    // A command at the bound is sent.
    const QByteArray atBound = BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdPlayTrack, QString(maxString, QLatin1Char('x')));
    QCOMPARE(atBound.size(),
             BinaryBridgeCodec::kCommandHeaderBytes + qsizetype(BinaryBridgeCodec::kMaxCommandPayloadBytes));
    QVERIFY(client.sendBinaryCommand(atBound));
    QCOMPARE(sent.size(), 1);
    QVERIFY(errors.isEmpty());
}

void BridgeClientTest::stringsPastTheOldLengthLimitCrossWhole() {
    // Mirrored by ffi::tests::strings_past_the_old_length_limit_cross_the_bridge_whole_both_ways.
    const QString text = stringPastTheOldLengthLimit();
    const QByteArray utf8 = text.toUtf8();
    QVERIFY(utf8.size() > 65535);

    // To Rust: the command carries every byte, with a u32 length.
    const QByteArray command =
        BinaryBridgeCodec::encodeCommandString(BinaryBridgeCodec::CmdPlayTrack, text);
    const auto *bytes = reinterpret_cast<const uchar *>(command.constData());
    QCOMPARE(command.size(), BinaryBridgeCodec::kCommandHeaderBytes + 4 + utf8.size());
    QCOMPARE(qFromLittleEndian<quint16>(bytes), quint16(BinaryBridgeCodec::CmdPlayTrack));
    QCOMPARE(qFromLittleEndian<quint32>(bytes + 2), quint32(4 + utf8.size()));
    QCOMPARE(qFromLittleEndian<quint32>(bytes + 6), quint32(utf8.size()));
    QCOMPARE(command.mid(10), utf8);

    // From Rust: an error packet with the same string decodes whole.
    QByteArray payload;
    QDataStream payloadStream(&payload, QIODevice::WriteOnly);
    payloadStream.setByteOrder(QDataStream::LittleEndian);
    // A system error with no subject, then the message, no system's text,
    // and no track that failed to play.
    payloadStream << quint8(0) << quint8(1) << quint32(0) << quint32(utf8.size());
    payload.append(utf8);
    payload.append(QByteArray(5, '\0'));
    const auto packetWith = [](const QByteArray &section) {
        QByteArray packet;
        QDataStream header(&packet, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header << quint32(0xFE550001u) << quint32(16 + section.size())
               << quint16(BinaryBridgeCodec::SectionError) << quint16(0)
               << quint32(section.size());
        packet.append(section);
        return packet;
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packetWith(payload), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.errorMessage, text);

    // A length past the end of the section is refused.
    QByteArray corrupt = payload;
    qToLittleEndian<quint32>(quint32(utf8.size() + 1), corrupt.data() + 6);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWith(corrupt), &decoded, &error));
    qToLittleEndian<quint32>(std::numeric_limits<quint32>::max(), corrupt.data() + 6);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWith(corrupt), &decoded, &error));
}

void BridgeClientTest::playAtDoesNotEmitImmediateSnapshotChanged() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_selectedQueueIndex = 2;

    QSignalSpy snapshotSpy(&client, SIGNAL(snapshotChanged()));

    client.playAt(9);

    QCOMPARE(snapshotSpy.count(), 0);
    QCOMPARE(client.m_selectedQueueIndex, 2);
}

void BridgeClientTest::playAtKeepsTheClockUntilTheEngineSwitches() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.0, 1)));
    const quint64 epoch = client.playbackClock()->state().epoch;

    // Playing the current track again: until the engine switches, its
    // snapshots describe the run that still plays.
    QSignalSpy playbackSpy(&client, &BridgeClient::playbackChanged);
    client.playAt(0);
    QCoreApplication::processEvents();
    QCOMPARE(playbackSpy.count(), 0);
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.1, 1)));
    QVERIFY(std::abs(clockPosition(client) - 120.1) < 0.2);
    QCOMPARE(client.playbackClock()->state().epoch, epoch);

    // The new run has a new track token, and starts over.
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 0.02, 2)));
    QVERIFY(clockPosition(client) < 0.2);
    QVERIFY(client.playbackClock()->state().epoch > epoch);
    QCOMPARE(client.playbackClock()->state().trackToken, quint64{2});
}

void BridgeClientTest::trackSwitchReanchorsBeforeSpectrogramData_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("action");
    for (int mode = 0; mode < 2; ++mode) {
        for (int action = 0; action < 9; ++action) {
            QTest::newRow(qPrintable(QStringLiteral("mode-%1-action-%2").arg(mode).arg(action)))
                << mode << action;
        }
    }
}

void BridgeClientTest::trackSwitchReanchorsBeforeSpectrogramData() {
    QFETCH(int, mode);
    QFETCH(int, action);
    BridgeClient client;
    isolateBridgeClient(client);
    const QString oldPath = QStringLiteral("/fixture/old.wav");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(oldPath, 120.0, 1)));
    client.m_pendingSeek = true;
    client.m_pendingSeekTargetSeconds = 90.0;
    client.m_pendingSeekSerial = 1;
    client.playbackClock()->holdAt(90.0);

    SpectrogramItem item;
    item.setDisplayMode(mode);
    feedTrackData(item, 1);
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);

    const QString newPath = QStringLiteral("/fixture/new.wav");
    switch (action) {
    case 0: client.next(); break;
    case 1: client.previous(); break;
    case 2: client.playTrack(newPath); break;
    case 3: client.replaceWithPaths({newPath}); break;
    case 4: client.replaceAlbumByKey(QStringLiteral("artist"), QStringLiteral("album")); break;
    case 5: client.replaceArtistByName(QStringLiteral("artist")); break;
    case 6: client.replaceRootByPath(QStringLiteral("/fixture")); break;
    case 7: client.replaceAllLibraryTracks(); break;
    case 8: client.playAt(1); break;
    }
    // The pending seek still holds the clock until the engine switches.
    QCOMPARE(clockPosition(client), 90.0);
    const quint64 epoch = client.playbackClock()->state().epoch;
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(newPath, 0.05, 2)));

    QVERIFY(!client.m_pendingSeek);
    QVERIFY(clockPosition(client) < 0.3);
    QVERIFY(client.playbackClock()->state().epoch > epoch);
    if (mode == 1) {
        // Centered views follow a new track before its data arrives.
        QVERIFY(!item.m_positionJumpHoldActive);
        QVERIFY(item.m_positionSeconds < 0.3);
    } else {
        // Rolling history remains continuous until the worker resets it.
        QVERIFY(item.m_positionJumpHoldActive);
        QVERIFY(item.m_positionSeconds >= 90.0);
        feedTrackData(item, 2);
        QVERIFY(!item.m_positionJumpHoldActive);
        QVERIFY(item.m_positionSeconds < 0.3);
    }
}

void BridgeClientTest::sameFileReplayReanchorsByTrackToken_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("rolling") << 0;
    QTest::newRow("centered") << 1;
}

void BridgeClientTest::sameFileReplayReanchorsByTrackToken() {
    // Repeat-one and a file queued twice start the same path again without
    // a user command. Only the track token tells the new play apart.
    QFETCH(int, mode);
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/fixture/track.wav");
    auto snapshot = playbackSnapshot(path, 179.9, 4);
    snapshot.playback.currentQueueIndex = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));

    SpectrogramItem item;
    item.setDisplayMode(mode);
    feedTrackData(item, 4);
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);

    const quint64 epoch = client.playbackClock()->state().epoch;
    snapshot = playbackSnapshot(path, 179.95, 4);
    snapshot.playback.currentQueueIndex = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.playbackClock()->state().epoch, epoch);
    QVERIFY(!item.m_positionJumpHoldActive);

    snapshot = playbackSnapshot(path, 0.05, 5);
    snapshot.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.playbackClock()->state().epoch, epoch + 1);
    QCOMPARE(client.m_currentTrackToken, quint64{5});
    QCOMPARE(client.m_playingQueueIndex, 1);
    QVERIFY(clockPosition(client) < 0.3);
    if (mode == 1) {
        QVERIFY(!item.m_positionJumpHoldActive);
        QVERIFY(item.m_positionSeconds < 0.3);
    } else {
        // Rolling history remains continuous until the worker resets it.
        QVERIFY(item.m_positionJumpHoldActive);
    }
}

void BridgeClientTest::stopAfterCurrentNamesThePlayAndFollowsTheEngine() {
    BridgeClient client;
    isolateBridgeClient(client);
    auto snapshot = playbackSnapshot(QStringLiteral("/fixture/track.wav"), 10.0, 4);
    snapshot.playback.playSerial = 0xFFFF'FFFF'0000'000AULL;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QByteArray sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &command) {
        sent = command;
        return true;
    };
    client.setStopAfterCurrent(true);
    QCOMPARE(sent, QByteArray::fromHex("5900090000000a000000ffffffff01"));
    QVERIFY(!client.stopAfterCurrent());
    snapshot.playback.stopAfterCurrent = true;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollPlaybackChanged);
    QVERIFY(client.stopAfterCurrent());
    client.setStopAfterCurrent(false);
    QCOMPARE(sent, QByteArray::fromHex("5900090000000a000000ffffffff00"));
    snapshot.playback.stopAfterCurrent = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.stopAfterCurrent());
}

void BridgeClientTest::playSerialFollowsTheBridge() {
    // The bridge advances the serial for each play, also of the same file
    // and of a stopped track played again; the client passes it on as a
    // change of the track's identity.
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/fixture/track.wav");
    auto snapshot = playbackSnapshot(path, 10.0, 4);
    snapshot.playback.currentQueueIndex = 0;
    snapshot.playback.playSerial = 3;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentPlaySerial(), 3.0);
    QVERIFY(client.m_pollTrackIdentityChanged);

    // A snapshot of the same play, as after a seek or a pause, keeps it and
    // tells of no new track.
    snapshot = playbackSnapshot(path, 90.0, 4);
    snapshot.playback.currentQueueIndex = 0;
    snapshot.playback.state = 2;
    snapshot.playback.playSerial = 3;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentPlaySerial(), 3.0);
    QVERIFY(!client.m_pollTrackIdentityChanged);

    // Played again: same path, row and track token, a new play.
    snapshot = playbackSnapshot(path, 0.0, 4);
    snapshot.playback.currentQueueIndex = 0;
    snapshot.playback.playSerial = 4;
    client.resetPollChanges();
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentPlaySerial(), 4.0);
    QVERIFY(client.m_pollTrackIdentityChanged);
}

void BridgeClientTest::noOpNextPreservesPosition() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/fixture/last.wav");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.0, 3)));
    const quint64 epoch = client.playbackClock()->state().epoch;
    client.next();
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.1, 3)));
    QVERIFY(std::abs(clockPosition(client) - 120.1) < 0.2);
    QCOMPARE(client.playbackClock()->state().epoch, epoch);
}

void BridgeClientTest::playWhilePlayingSendsOnePlayCommandAndNoError() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &command) {
        sent.push_back(command);
        return true;
    };
    const QString path = QStringLiteral("/fixture/playing.wav");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 4.0, 1)));
    QCOMPARE(client.playbackState(), QStringLiteral("Playing"));
    QSignalSpy errorSpy(&client, &BridgeClient::bridgeError);
    const QByteArray play = BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdPlay);

    // Play during playback is a valid command: the transport bar and MPRIS
    // each pass it on once, and the backend keeps playing.
    client.play();
    QCOMPARE(sent, QList<QByteArray>{play});
    MprisController controller(&client);
    controller.play();
    QCOMPARE(sent, (QList<QByteArray>{play, play}));
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 10.0, 1)));
    QCoreApplication::processEvents();
    QCOMPARE(client.playbackState(), QStringLiteral("Playing"));
    QVERIFY(std::abs(clockPosition(client) - 10.0) < 0.2);
    QCOMPARE(errorSpy.count(), 0);

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::queueSnapshotKeepsRawCoverPathsInRows() {
    BridgeClient client;
    isolateBridgeClient(client);

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.queue.present = true;
    snapshot.queue.len = 1;
    snapshot.queue.selectedIndex = 0;
    snapshot.queue.totalDurationSeconds = 185.0;
    snapshot.queue.unknownDurationCount = 0;
    snapshot.queue.tracks.push_back(BinaryBridgeCodec::DecodedQueueTrack{
        QStringLiteral("Track A"),
        QStringLiteral("Artist A"),
        QStringLiteral("Album A"),
        QStringLiteral("/music/Artist A/Album A/cover.jpg"),
        QStringLiteral("Electronic"),
        2024,
        1,
        185.0f,
        QStringLiteral("/music/Artist A/Album A/01 - Track A.flac"),
    });

    QVERIFY(client.processBinarySnapshot(snapshot));

    auto *rows = qobject_cast<QueueRowsModel *>(client.queueRows());
    QVERIFY(rows != nullptr);
    QCOMPARE(rows->rowCount(), 1);
    QCOMPARE(
        rows->data(rows->index(0, 0), QueueRowsModel::CoverPathRole).toString(),
        QStringLiteral("/music/Artist A/Album A/cover.jpg"));
}

// The queue's total is written as the transport and the rows write a
// time, with no leading zero on the minutes, and as a floor in words while
// a queued track's length is unknown, not "01:49+?".
void BridgeClientTest::queueTotalReadsAsAClockTime() {
    BridgeClient client;
    isolateBridgeClient(client);
    QCOMPARE(client.queueDurationText(), QStringLiteral("0:00"));

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.queue.present = true;
    snapshot.queue.len = 1;
    snapshot.queue.selectedIndex = 0;
    snapshot.queue.tracks.push_back(BinaryBridgeCodec::DecodedQueueTrack{
        QStringLiteral("Track A"), QStringLiteral("Artist A"), QStringLiteral("Album A"), QString(),
        QStringLiteral("Electronic"), 2024, 1, 109.0f, QStringLiteral("/music/Artist A/Album A/01.flac"),
    });
    const auto totalFor = [&](double seconds, int unknown) {
        snapshot.queue.totalDurationSeconds = seconds;
        snapshot.queue.unknownDurationCount = unknown;
        client.processBinarySnapshot(snapshot);
        return client.queueDurationText();
    };
    QCOMPARE(totalFor(109.0, 0), QStringLiteral("1:49"));
    QCOMPARE(totalFor(649.0, 0), QStringLiteral("10:49"));
    QCOMPARE(totalFor(3952.0, 0), QStringLiteral("1:05:52"));
    const QString atLeast = totalFor(109.0, 1);
    QVERIFY2(!atLeast.contains(QStringLiteral("+?")), qPrintable(atLeast));
    QVERIFY2(atLeast.contains(QStringLiteral("1:49")) && !atLeast.contains(QStringLiteral("01:49")),
             qPrintable(atLeast));
    QCOMPARE(atLeast, QStringLiteral("at least 1:49"));
}

void BridgeClientTest::queuePathFallbackUsesCachedFirstIndex() {
    BridgeClient client;
    isolateBridgeClient(client);

    const QString duplicatePath = QStringLiteral("/music/Artist/Album/duplicate.flac");

    BinaryBridgeCodec::DecodedSnapshot queueSnapshot;
    queueSnapshot.queue.present = true;
    queueSnapshot.queue.len = 3;
    queueSnapshot.queue.selectedIndex = 0;
    queueSnapshot.queue.totalDurationSeconds = 540.0;
    queueSnapshot.queue.unknownDurationCount = 0;
    queueSnapshot.queue.tracks.push_back(BinaryBridgeCodec::DecodedQueueTrack{
        QStringLiteral("Duplicate First"),
        QStringLiteral("Artist"),
        QStringLiteral("Album"),
        QStringLiteral(),
        QStringLiteral("Electronic"),
        2024,
        1,
        180.0f,
        duplicatePath,
    });
    queueSnapshot.queue.tracks.push_back(BinaryBridgeCodec::DecodedQueueTrack{
        QStringLiteral("Middle"),
        QStringLiteral("Artist"),
        QStringLiteral("Album"),
        QStringLiteral(),
        QStringLiteral("Electronic"),
        2024,
        2,
        180.0f,
        QStringLiteral("/music/Artist/Album/middle.flac"),
    });
    queueSnapshot.queue.tracks.push_back(BinaryBridgeCodec::DecodedQueueTrack{
        QStringLiteral("Duplicate Second"),
        QStringLiteral("Artist"),
        QStringLiteral("Album"),
        QStringLiteral(),
        QStringLiteral("Electronic"),
        2024,
        3,
        180.0f,
        duplicatePath,
    });

    QVERIFY(client.processBinarySnapshot(queueSnapshot));
    QCOMPARE(client.queuePathFirstIndex(duplicatePath), 0);

    BinaryBridgeCodec::DecodedSnapshot playbackSnapshot;
    playbackSnapshot.playback.present = true;
    playbackSnapshot.playback.state = 1;
    playbackSnapshot.playback.currentQueueIndex = -1;
    playbackSnapshot.playback.currentPath = duplicatePath;

    QVERIFY(client.processBinarySnapshot(playbackSnapshot));
    QCOMPARE(client.m_playingQueueIndex, 0);
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("Duplicate First"));
}

namespace {

BinaryBridgeCodec::DecodedQueueTrack queueTrack(const QString &path, const QString &title = {}) {
    BinaryBridgeCodec::DecodedQueueTrack track;
    track.title = title.isEmpty() ? QFileInfo(path).fileName() : title;
    track.path = path;
    track.lengthSeconds = 60.0f;
    return track;
}

// A snapshot with the whole queue of `paths` at `revision`.
BinaryBridgeCodec::DecodedSnapshot fullQueueSnapshot(
    quint64 revision, const QStringList &paths, int selected = -1, quint64 selectionSerial = 0) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.queue.present = true;
    snapshot.queue.kind = BinaryBridgeCodec::QueueFull;
    snapshot.queue.revision = revision;
    snapshot.queue.len = static_cast<int>(paths.size());
    snapshot.queue.selectedIndex = selected;
    snapshot.queue.selectionSerial = selectionSerial;
    for (const QString &path : paths) {
        snapshot.queue.tracks.push_back(queueTrack(path));
    }
    return snapshot;
}

// A snapshot with `ops` from `base` to `revision`, which leave `len` rows.
BinaryBridgeCodec::DecodedSnapshot queueDeltaSnapshot(
    quint64 base,
    quint64 revision,
    int len,
    QVector<BinaryBridgeCodec::DecodedQueueOp> ops,
    int selected = -1,
    quint64 selectionSerial = 0) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.queue.present = true;
    snapshot.queue.kind = BinaryBridgeCodec::QueueDelta;
    snapshot.queue.baseRevision = base;
    snapshot.queue.revision = revision;
    snapshot.queue.len = len;
    snapshot.queue.selectedIndex = selected;
    snapshot.queue.selectionSerial = selectionSerial;
    snapshot.queue.ops = std::move(ops);
    return snapshot;
}

BinaryBridgeCodec::DecodedQueueOp queueOp(
    int type, int index, int countOrTo = 0, QVector<BinaryBridgeCodec::DecodedQueueTrack> tracks = {}) {
    BinaryBridgeCodec::DecodedQueueOp op;
    op.type = type;
    op.index = index;
    if (type == BinaryBridgeCodec::QueueOpRemove) {
        op.count = countOrTo;
    } else if (type == BinaryBridgeCodec::QueueOpMove) {
        op.to = countOrTo;
    }
    op.tracks = std::move(tracks);
    return op;
}

QStringList queuePaths(const BridgeClient &client) {
    QStringList paths;
    for (int index = 0; index < client.queueLength(); ++index) {
        paths.push_back(client.queuePathAt(index));
    }
    return paths;
}

QStringList numberedPaths(int count) {
    QStringList paths;
    for (int index = 0; index < count; ++index) {
        paths.push_back(QStringLiteral("/music/%1.flac").arg(index));
    }
    return paths;
}

// Counts the row signals of the client's queue model.
struct QueueRowSignals {
    explicit QueueRowSignals(QAbstractItemModel *model)
        : resets(model, &QAbstractItemModel::modelReset),
          inserts(model, &QAbstractItemModel::rowsInserted),
          removes(model, &QAbstractItemModel::rowsRemoved),
          moves(model, &QAbstractItemModel::rowsMoved),
          updates(model, &QAbstractItemModel::dataChanged) {}

    QSignalSpy resets;
    QSignalSpy inserts;
    QSignalSpy removes;
    QSignalSpy moves;
    QSignalSpy updates;
};

// Little-endian writers for building packets as the Rust relay does.
template <typename T>
void putLe(QByteArray &out, T value) {
    const T little = qToLittleEndian(value);
    out.append(reinterpret_cast<const char *>(&little), static_cast<qsizetype>(sizeof(T)));
}

void putString(QByteArray &out, const QString &value) {
    const QByteArray utf8 = value.toUtf8();
    putLe<quint32>(out, static_cast<quint32>(utf8.size()));
    out.append(utf8);
}

void putQueueRow(QByteArray &out, const QString &path, const QString &title) {
    putString(out, title);
    // Artist, album and cover path, the cover stamp, and genre.
    for (int i = 0; i < 3; ++i) {
        putString(out, QString{});
    }
    putLe<quint64>(out, 0);
    putString(out, QString{});
    putLe<qint32>(out, std::numeric_limits<qint32>::min());
    putLe<quint16>(out, 0);
    const float seconds = 60.0f;
    quint32 bits = 0;
    std::memcpy(&bits, &seconds, sizeof(bits));
    putLe<quint32>(out, bits);
    putString(out, path);
}

void putQueueHeader(
    QByteArray &out, quint8 kind, quint64 revision, quint32 len, quint64 selectionSerial = 0) {
    putLe<quint8>(out, kind);
    putLe<quint64>(out, revision);
    putLe<quint32>(out, len);
    putLe<qint32>(out, -1);
    putLe<quint64>(out, selectionSerial);
    const double total = 60.0 * len;
    quint64 bits = 0;
    std::memcpy(&bits, &total, sizeof(bits));
    putLe<quint64>(out, bits);
    putLe<quint32>(out, 0);
}

QByteArray queuePacket(const QByteArray &section) {
    QByteArray packet;
    putLe<quint32>(packet, BinaryBridgeCodec::kSnapshotMagic);
    putLe<quint32>(packet, static_cast<quint32>(12 + 4 + section.size()));
    putLe<quint16>(packet, BinaryBridgeCodec::SectionQueue);
    putLe<quint16>(packet, 0);
    putLe<quint32>(packet, static_cast<quint32>(section.size()));
    packet.append(section);
    return packet;
}

} // namespace

void BridgeClientTest::queueUndoSectionIsDecoded() {
    // Mirrored by queue_undo_section_layout_matches_the_qt_decoder in
    // src/frontend_bridge/ffi.rs.
    QByteArray section;
    putLe<quint64>(section, 7);
    putLe<quint8>(section, BinaryBridgeCodec::QueueUndoRemoved);
    putLe<quint64>(section, 6);
    putLe<quint8>(section, BinaryBridgeCodec::QueueUndoMoved);
    putLe<quint64>(section, 5);
    putLe<quint64>(section, 9);
    putLe<quint32>(section, 2);
    for (quint32 value : {1u, 2u, 6u, 1u}) {
        putLe<quint32>(section, value);
    }
    const auto packet = [](const QByteArray &payload) {
        QByteArray out;
        putLe<quint32>(out, BinaryBridgeCodec::kSnapshotMagic);
        putLe<quint32>(out, static_cast<quint32>(12 + 4 + payload.size()));
        putLe<quint16>(out, BinaryBridgeCodec::SectionQueueUndo);
        putLe<quint16>(out, 0);
        putLe<quint32>(out, static_cast<quint32>(payload.size()));
        out.append(payload);
        return out;
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(section), &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.queueUndo.present);
    QCOMPARE(decoded.queueUndo.offerId, quint64(7));
    QCOMPARE(decoded.queueUndo.kind, int(BinaryBridgeCodec::QueueUndoRemoved));
    QCOMPARE(decoded.queueUndo.redoId, quint64(6));
    QCOMPARE(decoded.queueUndo.redoKind, int(BinaryBridgeCodec::QueueUndoMoved));
    QCOMPARE(decoded.queueUndo.restoredId, quint64(5));
    QCOMPARE(decoded.queueUndo.restoredRevision, quint64(9));
    QCOMPARE(decoded.queueUndo.restoredRanges,
             (QVector<QPair<int, int>>{{1, 2}, {6, 1}}));
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(packet(QByteArray(38, '\0')), &decoded, &error));
    QCOMPARE(decoded.queueUndo.offerId, quint64(0));
    QCOMPARE(decoded.queueUndo.redoId, quint64(0));
    QCOMPARE(decoded.queueUndo.redoKind, int(BinaryBridgeCodec::QueueUndoNone));

    // A move, an addition, and an addition marked to play next, the last
    // kind the backend sends, as queue_undo_kinds_keep_their_values_on_the_wire
    // encodes them.
    QByteArray moved = section;
    moved[8] = 4;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(moved), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.queueUndo.kind, int(BinaryBridgeCodec::QueueUndoMoved));
    QByteArray added = section;
    added[8] = 5;
    added[17] = 5;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(added), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.queueUndo.kind, int(BinaryBridgeCodec::QueueUndoAdded));
    QCOMPARE(decoded.queueUndo.redoKind, int(BinaryBridgeCodec::QueueUndoAdded));
    QByteArray playedNext = section;
    playedNext[8] = 6;
    playedNext[17] = 6;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(playedNext), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.queueUndo.kind, int(BinaryBridgeCodec::QueueUndoPlayedNext));
    QCOMPARE(decoded.queueUndo.redoKind, int(BinaryBridgeCodec::QueueUndoPlayedNext));
    QCOMPARE(int(BinaryBridgeCodec::QueueUndoLast), 6);

    // An unknown kind, a range count past the payload, and trailing bytes
    // are refused.
    QByteArray unknownKind = section;
    unknownKind[8] = 7;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(unknownKind), &decoded, &error));
    QByteArray unknownRedoKind = section;
    unknownRedoKind[17] = 7;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(unknownRedoKind), &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(section.left(section.size() - 4)),
                                                     &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(section + QByteArray(1, '\0')),
                                                     &decoded, &error));
}

void BridgeClientTest::undoSendsTheOfferedChangeAndSelectsTheRestoredRowsOnce() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changed(&client, &BridgeClient::queueUndoChanged);
    QSignalSpy restored(&client, &BridgeClient::queueUndoRestored);

    // Nothing is offered: nothing is sent.
    client.undoQueueChange();
    QVERIFY(sent.isEmpty());

    auto snapshot = fullQueueSnapshot(4, numberedPaths(3));
    snapshot.queueUndo.present = true;
    snapshot.queueUndo.offerId = 11;
    snapshot.queueUndo.kind = BinaryBridgeCodec::QueueUndoRemoved;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(changed.count(), 1);
    QCOMPARE(client.queueUndoId(), 11.0);
    QCOMPARE(client.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoRemoved));
    client.undoQueueChange();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0], BinaryBridgeCodec::encodeCommandU64(BinaryBridgeCodec::CmdUndoQueueChange, 11));
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(68));

    // The undo's rows arrive with the rows they name, and are selected once.
    snapshot = fullQueueSnapshot(6, numberedPaths(5));
    snapshot.queueUndo.present = true;
    snapshot.queueUndo.restoredId = 11;
    snapshot.queueUndo.restoredRevision = 6;
    snapshot.queueUndo.restoredRanges = {{1, 1}, {3, 2}};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.queueUndoId(), 0.0);
    QCOMPARE(changed.count(), 2);
    QCOMPARE(restored.count(), 1);
    QCOMPARE(restored[0][0].toList(), (QVariantList{1, 3, 4}));
    snapshot.queue = {};
    client.processBinarySnapshot(snapshot);
    QCOMPARE(restored.count(), 1);

    // Rows the UI does not have yet are not selected.
    snapshot = fullQueueSnapshot(7, numberedPaths(5));
    snapshot.queueUndo.present = true;
    snapshot.queueUndo.restoredId = 12;
    snapshot.queueUndo.restoredRevision = 8;
    snapshot.queueUndo.restoredRanges = {{0, 1}};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(restored.count(), 1);
}

void BridgeClientTest::redoSendsTheOfferedRedoAndFollowsItsKind() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changed(&client, &BridgeClient::queueUndoChanged);

    // Nothing is offered: nothing is sent.
    client.redoQueueChange();
    QVERIFY(sent.isEmpty());

    auto snapshot = fullQueueSnapshot(4, numberedPaths(3));
    snapshot.queueUndo.present = true;
    snapshot.queueUndo.redoId = 12;
    snapshot.queueUndo.redoKind = BinaryBridgeCodec::QueueUndoReplaced;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(changed.count(), 1);
    QCOMPARE(client.queueUndoId(), 0.0);
    QCOMPARE(client.queueRedoId(), 12.0);
    QCOMPARE(client.queueRedoKind(), int(BinaryBridgeCodec::QueueUndoReplaced));
    client.redoQueueChange();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0], BinaryBridgeCodec::encodeCommandU64(BinaryBridgeCodec::CmdRedoQueueChange, 12));
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(79));

    // The redo made its change again, which can be undone.
    snapshot = fullQueueSnapshot(5, numberedPaths(2));
    snapshot.queueUndo.present = true;
    snapshot.queueUndo.offerId = 13;
    snapshot.queueUndo.kind = BinaryBridgeCodec::QueueUndoReplaced;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(changed.count(), 2);
    QCOMPARE(client.queueRedoId(), 0.0);
    QCOMPARE(client.queueRedoKind(), int(BinaryBridgeCodec::QueueUndoNone));
    QCOMPARE(client.queueUndoId(), 13.0);
    client.redoQueueChange();
    QCOMPARE(sent.size(), 1);
}

// Clearing the queue's selection clears the backend's too: a row inserted
// above the row that was selected does not select the row it moves down.
void BridgeClientTest::aClearedQueueSelectionStaysClearedAsRowsAreInserted() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac", "d.flac"}) {
        const QString path = base + QLatin1Char('/') + QLatin1String(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(path);
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    // A queue an earlier test left behind is cleared first.
    bridge.clearQueue();
    bridge.appendPaths(paths.first(3));
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 3 && bridge.queuePathAt(2) == paths[2], 10000);
    bridge.selectQueueIndex(1);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 1, 10000);

    bridge.selectQueueIndex(-1);
    QCOMPARE(bridge.selectedQueueIndex(), -1);
    bridge.insertPaths(QStringList{paths[3]}, 0);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 4 && bridge.queuePathAt(0) == paths[3], 10000);
    QCOMPARE(bridge.selectedQueueIndex(), -1);
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
}

void BridgeClientTest::removedAndReplacedRowsComeBackThroughTheBackend() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac", "d.flac"}) {
        const QString path = base + QLatin1Char('/') + QLatin1String(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(path);
    }
    const QStringList queued = paths.first(3);
    const QString replacement = paths.last();
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    QSignalSpy restored(&bridge, &BridgeClient::queueUndoRestored);
    // A queue an earlier test left behind is cleared first.
    bridge.clearQueue();
    bridge.appendPaths(queued);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 3 && bridge.queuePathAt(0) == queued[0]
                                 && bridge.queuePathAt(2) == queued[2],
                             10000);
    // Adding the tracks is a step of the history, under each change after it.
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded), 10000);
    bridge.selectQueueIndex(1);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 1, 10000);

    // The Edit menu's Undo acts on what the backend offers: a removal.
    bridge.removeAt(1);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 2
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoRemoved,
                             10000);
    QVERIFY(bridge.queueUndoId() > 0);
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 3, 10000);
    for (int i = 0; i < queued.size(); ++i) {
        QCOMPARE(bridge.queuePathAt(i), queued[i]);
    }
    QTRY_COMPARE(restored.count(), 1);
    QCOMPARE(restored[0][0].toList(), QVariantList{1});
    QTRY_COMPARE(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded));

    // Playing an album replaces the queue, and the undo outlives its start.
    bridge.replaceWithPaths({replacement});
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 1 && bridge.queuePathAt(0) == replacement
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoReplaced,
                             10000);
    QVERIFY(bridge.queueUndoId() > 0);
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 3, 10000);
    for (int i = 0; i < queued.size(); ++i) {
        QCOMPARE(bridge.queuePathAt(i), queued[i]);
    }
    QTRY_COMPARE(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded));
    // Leave no queue of removed fixtures to the tests after this one.
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
}

namespace {

// The places the client's queue model gives its rows among the rows
// marked to play next, 0 for a row not marked.
QVector<int> playNextPlaces(BridgeClient &client) {
    auto *model = qobject_cast<QAbstractItemModel *>(client.queueRows());
    QVector<int> places;
    for (int row = 0; row < model->rowCount(); ++row) {
        places.push_back(model->index(row, 0).data(QueueRowsModel::PlayNextRole).toInt());
    }
    return places;
}

BinaryBridgeCodec::DecodedPlayNext playNextOf(quint64 revision, QVector<int> rows) {
    BinaryBridgeCodec::DecodedPlayNext playNext;
    playNext.present = true;
    playNext.revision = revision;
    playNext.rows = std::move(rows);
    return playNext;
}

} // namespace

void BridgeClientTest::playNextSectionIsDecoded() {
    // Mirrored by encode_play_next_section in src/frontend_bridge/ffi.rs.
    QByteArray section;
    putLe<quint64>(section, 9);
    putLe<quint32>(section, 3);
    for (quint32 row : {4u, 0u, 2u}) {
        putLe<quint32>(section, row);
    }
    const auto packet = [](const QByteArray &payload) {
        QByteArray out;
        putLe<quint32>(out, BinaryBridgeCodec::kSnapshotMagic);
        putLe<quint32>(out, static_cast<quint32>(12 + 4 + payload.size()));
        putLe<quint16>(out, BinaryBridgeCodec::SectionPlayNext);
        putLe<quint16>(out, 0);
        putLe<quint32>(out, static_cast<quint32>(payload.size()));
        out.append(payload);
        return out;
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(section), &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.playNext.present);
    QCOMPARE(decoded.playNext.revision, quint64(9));
    QCOMPARE(decoded.playNext.rows, (QVector<int>{4, 0, 2}));
    QByteArray truncated = section;
    truncated.chop(1);
    BinaryBridgeCodec::DecodedSnapshot refused;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(truncated), &refused, &error));
    QCOMPARE(qFromLittleEndian<quint16>(
                 BinaryBridgeCodec::encodeCommandTogglePlayNext(3, {1, 4}).constData()),
             quint16(83));
    QCOMPARE(int(BinaryBridgeCodec::CmdClearPlayNext), 84);
}

void BridgeClientTest::queueSearchSectionIsDecoded() {
    // Mirrored by encode_queue_search_event in src/frontend_bridge/ffi.rs.
    const auto sectionOf = [](quint32 best, std::initializer_list<quint32> rows) {
        QByteArray out;
        putLe<quint32>(out, 5);
        putLe<quint64>(out, 12);
        putLe<quint32>(out, best);
        putLe<quint32>(out, static_cast<quint32>(rows.size()));
        for (quint32 row : rows) {
            putLe<quint32>(out, row);
        }
        return out;
    };
    const QByteArray section = sectionOf(7, {0u, 7u, 7000u});
    const auto packet = [](const QByteArray &payload) {
        QByteArray out;
        putLe<quint32>(out, BinaryBridgeCodec::kSnapshotMagic);
        putLe<quint32>(out, static_cast<quint32>(12 + 4 + payload.size()));
        putLe<quint16>(out, BinaryBridgeCodec::SectionQueueSearch);
        putLe<quint16>(out, 0);
        putLe<quint32>(out, static_cast<quint32>(payload.size()));
        out.append(payload);
        return out;
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(section), &decoded, &error), qPrintable(error));
    QVERIFY(decoded.queueSearch.present);
    QCOMPARE(decoded.queueSearch.seq, quint32(5));
    QCOMPARE(decoded.queueSearch.revision, quint64(12));
    QCOMPARE(decoded.queueSearch.rows, (QVector<int>{0, 7, 7000}));
    QCOMPARE(decoded.queueSearch.bestRow, 7);
    // Nothing found has no best row.
    constexpr quint32 none = std::numeric_limits<quint32>::max();
    BinaryBridgeCodec::DecodedSnapshot empty;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet(sectionOf(none, {})), &empty, &error),
             qPrintable(error));
    QVERIFY(empty.queueSearch.rows.isEmpty());
    QCOMPARE(empty.queueSearch.bestRow, -1);
    // Truncated, rows out of order, or a best row that is not one of the
    // rows, it is refused.
    QByteArray truncated = section;
    truncated.chop(1);
    BinaryBridgeCodec::DecodedSnapshot refused;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(truncated), &refused, &error));
    BinaryBridgeCodec::DecodedSnapshot unordered;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(sectionOf(4, {4u, 4u})), &unordered, &error));
    for (quint32 best : {1u, none}) {
        BinaryBridgeCodec::DecodedSnapshot stray;
        QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(sectionOf(best, {0u, 7u})), &stray, &error));
    }
    BinaryBridgeCodec::DecodedSnapshot strayEmpty;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packet(sectionOf(0, {})), &strayEmpty, &error));

    // Mirrored by parse_queue_command in src/frontend_bridge/ffi.rs.
    QCOMPARE(int(BinaryBridgeCodec::CmdJumpTo), 85);
    const QByteArray query = BinaryBridgeCodec::encodeCommandQueueSearch(9, QStringLiteral("café"));
    QCOMPARE(qFromLittleEndian<quint16>(query.constData()), quint16(86));
    QByteArray payload;
    putLe<quint32>(payload, 9);
    putLe<quint32>(payload, 5);
    payload.append("caf\xc3\xa9");
    QCOMPARE(query.mid(6), payload);
}

// The client sends the query after a pause for typing, and once more for
// each change of its rows while the query stands; it takes only the
// results of the query it sent last, for the rows it has, which then
// follow their rows. Enter's jump names the row at the revision shown.
void BridgeClientTest::queueSearchTakesOnlyResultsOfItsQueryForTheRowsShown() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    auto *model = qobject_cast<QueueSearchResultsModel *>(client.queueSearchModel());
    QVERIFY(model != nullptr);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(4, numberedPaths(5))));
    const auto results = [](quint32 seq, quint64 revision, QVector<int> rows, int best = -1) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.queueSearch.present = true;
        snapshot.queueSearch.seq = seq;
        snapshot.queueSearch.revision = revision;
        snapshot.queueSearch.bestRow = best < 0 && !rows.isEmpty() ? rows.first() : best;
        snapshot.queueSearch.rows = std::move(rows);
        return snapshot;
    };
    const auto rows = [model]() {
        QVector<int> out;
        for (int i = 0; i < model->rowCount(); ++i) out.push_back(model->queueRowAt(i));
        return out;
    };
    // The seq of query command `command`, which is `query` with it.
    const auto seqOf = [](const QByteArray &command, const QString &query) {
        const quint32 seq = qFromLittleEndian<quint32>(command.constData() + 6);
        return command == BinaryBridgeCodec::encodeCommandQueueSearch(seq, query) ? seq : 0u;
    };
    const QString tune = QStringLiteral("some tune");

    client.setQueueSearchQuery(QStringLiteral("  some   tune "));
    QVERIFY(client.queueSearchBusy());
    QVERIFY(sent.isEmpty());
    QTRY_COMPARE(sent.size(), 1);
    const quint32 first = seqOf(sent[0], tune);
    QVERIFY(first > 0);
    // Another query's results, and results for other rows, are not taken.
    client.processBinarySnapshot(results(first - 1, 4, {1}));
    client.processBinarySnapshot(results(first, 3, {1}));
    QCOMPARE(model->rowCount(), 0);
    QVERIFY(client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), QString());
    client.processBinarySnapshot(results(first, 4, {1, 3}, 3));
    QCOMPARE(rows(), (QVector<int>{1, 3}));
    // The best row is the model's, for the palette to select.
    QCOMPARE(model->bestIndex(), 1);
    QVERIFY(!client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), tune);

    // A row put first: the results follow their rows, and the query is
    // searched again for the rows now, without the results waiting on it.
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(4, 5, 6,
        {queueOp(BinaryBridgeCodec::QueueOpInsert, 0, 0, {queueTrack(QStringLiteral("/music/new.flac"))})})));
    QCOMPARE(rows(), (QVector<int>{2, 4}));
    QVERIFY(!client.queueSearchBusy());
    QTRY_COMPARE(sent.size(), 2);
    const quint32 again = seqOf(sent[1], tune);
    QVERIFY(again > first);
    client.processBinarySnapshot(results(first, 5, {0}));
    QCOMPARE(rows(), (QVector<int>{2, 4}));
    client.processBinarySnapshot(results(again, 5, {0, 2, 4}));
    QCOMPARE(rows(), (QVector<int>{0, 2, 4}));

    // A new query: the reply to the one before, which comes while the new
    // one waits for its pause, is not taken for it.
    client.setQueueSearchQuery(QStringLiteral("other"));
    QVERIFY(client.queueSearchBusy());
    client.processBinarySnapshot(results(again, 5, {4}));
    QCOMPARE(rows(), (QVector<int>{0, 2, 4}));
    QVERIFY(client.queueSearchBusy());
    // The rows, and the query they answer, stay until its own results
    // arrive (#1039).
    QCOMPARE(client.queueSearchResultsQuery(), tune);
    QTRY_COMPARE(sent.size(), 3);
    const quint32 other = seqOf(sent[2], QStringLiteral("other"));
    QVERIFY(other > again);
    client.processBinarySnapshot(results(other, 5, {2}));
    QCOMPARE(rows(), (QVector<int>{2}));
    QVERIFY(!client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), QStringLiteral("other"));

    client.jumpToQueueRow(model->queueRowAt(0));
    QCOMPARE(sent.size(), 4);
    QCOMPARE(sent[3], BinaryBridgeCodec::encodeCommandQueueRow(BinaryBridgeCodec::CmdJumpTo, 5, 2));

    // A whole queue, also of rows that show as before, is new rows: the
    // results named the rows it replaced, and new ones are on their way.
    BinaryBridgeCodec::DecodedSnapshot same = fullQueueSnapshot(6, {});
    auto *queueModel = qobject_cast<QueueRowsModel *>(client.queueRows());
    for (int row = 0; row < queueModel->rowCount(); ++row) {
        const QueueRowData *data = queueModel->rowAt(row);
        same.queue.tracks.push_back(queueTrack(data->path, data->title));
    }
    same.queue.len = queueModel->rowCount();
    QVERIFY(client.processBinarySnapshot(same));
    QCOMPARE(model->rowCount(), 0);
    QVERIFY(client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), QString());
    QTRY_COMPARE(sent.size(), 5);
    const quint32 replaced = seqOf(sent[4], QStringLiteral("other"));
    QVERIFY(replaced > other);
    // Also after a search that found nothing: it is searched again, not
    // one that found nothing for the new rows.
    client.processBinarySnapshot(results(replaced, 6, {}));
    QVERIFY(!client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), QStringLiteral("other"));
    same.queue.revision = 7;
    QVERIFY(client.processBinarySnapshot(same));
    QVERIFY(client.queueSearchBusy());
    QCOMPARE(client.queueSearchResultsQuery(), QString());
    QTRY_COMPARE(sent.size(), 6);
    const quint32 refound = seqOf(sent[5], QStringLiteral("other"));
    QVERIFY(refound > replaced);
    client.processBinarySnapshot(results(refound, 7, {1}));
    QCOMPARE(rows(), (QVector<int>{1}));
    QVERIFY(!client.queueSearchBusy());

    // Cleared, at once: results on their way are dropped, and the queue's
    // changes start no searches.
    QCOMPARE(client.queueSearchResultsQuery(), QStringLiteral("other"));
    client.setQueueSearchQuery(QString());
    QVERIFY(!client.queueSearchBusy());
    QCOMPARE(model->rowCount(), 0);
    QCOMPARE(client.queueSearchResultsQuery(), QString());
    QCOMPARE(sent.size(), 7);
    QVERIFY(seqOf(sent[6], QString()) > refound);
    client.processBinarySnapshot(results(refound, 7, {0}));
    QCOMPARE(model->rowCount(), 0);
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(7, 8, queueModel->rowCount() - 1,
                                                             {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)})));
    QCOMPARE(client.m_queueRevision, quint64(8));
    QTest::qWait(50);
    QCOMPARE(sent.size(), 7);
}

// The rows show their places among the rows marked to play next, for the
// rows of the revision the marks come with; the marks follow their rows
// through row edits, and the commands name the rows the user sees.
void BridgeClientTest::playNextMarksNumberTheRowsOfTheirRevision() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy changed(&client, &BridgeClient::playNextChanged);
    auto *model = qobject_cast<QAbstractItemModel *>(client.queueRows());
    QSignalSpy dataChanged(model, &QAbstractItemModel::dataChanged);

    auto snapshot = fullQueueSnapshot(4, numberedPaths(5));
    snapshot.playNext = playNextOf(4, {3, 1});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 2, 0, 1, 0}));
    QCOMPARE(client.playNextCount(), 2);
    QCOMPARE(changed.count(), 1);
    QVERIFY(client.allPlayNext({1, 3}));
    QVERIFY(!client.allPlayNext({1, 2}));
    QVERIFY(!client.allPlayNext({}));
    QCOMPARE(client.playNextPlace(3), 1);

    // A removal and the marks it leaves, in one snapshot: each row whose
    // place changed, and only those, is told.
    dataChanged.clear();
    snapshot = queueDeltaSnapshot(4, 5, 4, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)});
    snapshot.playNext = playNextOf(5, {2, 0});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{2, 0, 1, 0}));
    QCOMPARE(changed.count(), 2);
    QCOMPARE(dataChanged.count(), 0);

    // Rows inserted without new marks: the marks move with their rows.
    snapshot = queueDeltaSnapshot(5, 6, 5,
        {queueOp(BinaryBridgeCodec::QueueOpInsert, 0, 0, {queueTrack(QStringLiteral("/music/new.flac"))})});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 2, 0, 1, 0}));

    // Unmarking one row renumbers the other.
    dataChanged.clear();
    snapshot = BinaryBridgeCodec::DecodedSnapshot{};
    snapshot.playNext = playNextOf(6, {1});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 1, 0, 0, 0}));
    QCOMPARE(changed.count(), 4);
    QCOMPARE(dataChanged.count(), 2);
    for (const auto &signal : dataChanged) {
        QCOMPARE(signal[2].value<QList<int>>(), QList<int>{QueueRowsModel::PlayNextRole});
    }

    // Removing the row marked first moves the others up a place, before
    // the marks for the rows it leaves come: their rows are told.
    snapshot.playNext = playNextOf(6, {3, 1});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 2, 0, 1, 0}));
    dataChanged.clear();
    snapshot = queueDeltaSnapshot(6, 7, 4, {queueOp(BinaryBridgeCodec::QueueOpRemove, 3, 1)});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 1, 0, 0}));
    QCOMPARE(dataChanged.count(), 1);
    QCOMPARE(dataChanged[0][0].toModelIndex().row(), 1);

    // Every row marked, and the first one removed: one signal for the run
    // of rows renumbered.
    snapshot = BinaryBridgeCodec::DecodedSnapshot{};
    snapshot.playNext = playNextOf(7, {0, 1, 2, 3});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{1, 2, 3, 4}));
    dataChanged.clear();
    snapshot = queueDeltaSnapshot(7, 8, 3, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{1, 2, 3}));
    QCOMPARE(dataChanged.count(), 1);
    QCOMPARE(dataChanged[0][0].toModelIndex().row(), 0);
    QCOMPARE(dataChanged[0][1].toModelIndex().row(), 2);
    snapshot = queueDeltaSnapshot(8, 9, 4,
        {queueOp(BinaryBridgeCodec::QueueOpInsert, 3, 0, {queueTrack(QStringLiteral("/music/back.flac"))})});
    QVERIFY(client.processBinarySnapshot(snapshot));

    // Marks for rows the client does not have show none.
    snapshot = BinaryBridgeCodec::DecodedSnapshot{};
    snapshot.playNext = playNextOf(99, {2});
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(playNextPlaces(client), (QVector<int>{0, 0, 0, 0}));
    QCOMPARE(client.playNextCount(), 0);

    // Q names the rows at the revision shown, in the queue's order; Clear
    // Play Next is sent only while a row is marked.
    client.clearPlayNext();
    QVERIFY(sent.isEmpty());
    client.togglePlayNext({3, 1, 1, 99});
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0], BinaryBridgeCodec::encodeCommandTogglePlayNext(9, {1, 3}));
    snapshot.playNext = playNextOf(9, {1});
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.clearPlayNext();
    QCOMPARE(sent.size(), 2);
    QCOMPARE(sent[1],
             BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdClearPlayNext));
    client.togglePlayNext({});
    QCOMPARE(sent.size(), 2);
}

// Marks go through the backend, which owns them, and come back with the
// rows an undone removal brings back, in their places.
void BridgeClientTest::marksComeBackWithAnUndoneRemovalThroughTheBackend() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac", "d.flac"}) {
        const QString path = base + QLatin1Char('/') + QLatin1String(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(path);
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    // A queue an earlier test left behind is cleared first.
    bridge.clearQueue();
    bridge.appendPaths(paths);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 4 && bridge.queuePathAt(0) == paths[0]
                                 && bridge.queuePathAt(3) == paths[3],
                             10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded), 10000);

    // Rows 3 and 1, which join in the queue's order, then row 2.
    bridge.togglePlayNext({3, 1});
    QTRY_COMPARE_WITH_TIMEOUT(playNextPlaces(bridge), (QVector<int>{0, 1, 0, 2}), 10000);
    bridge.togglePlayNext({2});
    QTRY_COMPARE_WITH_TIMEOUT(playNextPlaces(bridge), (QVector<int>{0, 1, 3, 2}), 10000);

    bridge.removeAt(1);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 3
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoRemoved,
                             10000);
    QTRY_COMPARE_WITH_TIMEOUT(playNextPlaces(bridge), (QVector<int>{0, 2, 1}), 10000);
    // Marking is no change to undo: the removal stays offered.
    bridge.togglePlayNext({0});
    QTRY_COMPARE_WITH_TIMEOUT(playNextPlaces(bridge), (QVector<int>{3, 2, 1}), 10000);
    QCOMPARE(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoRemoved));
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 4, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(playNextPlaces(bridge), (QVector<int>{4, 1, 3, 2}), 10000);

    bridge.clearPlayNext();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.playNextCount(), 0, 10000);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));
    // Leave no queue of removed fixtures to the tests after this one.
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
}

void BridgeClientTest::aClearedQueueComesBackAndGoesAgainThroughTheBackend() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac"}) {
        const QString path = base + QLatin1Char('/') + QLatin1String(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(path);
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    // A queue an earlier test left behind is cleared first.
    bridge.clearQueue();
    bridge.appendPaths(paths);
    // This queue, not one an earlier test left in the saved session.
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 3 && bridge.queuePathAt(0) == paths[0]
                                 && bridge.queuePathAt(2) == paths[2],
                             10000);
    bridge.selectQueueIndex(1);

    bridge.clearQueue();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 0
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoCleared,
                             10000);
    const double cleared = bridge.queueUndoId();
    QSignalSpy restored(&bridge, &BridgeClient::queueUndoRestored);
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 3, 10000);
    for (int i = 0; i < paths.size(); ++i) {
        QCOMPARE(bridge.queuePathAt(i), paths[i]);
    }
    QTRY_COMPARE(restored.count(), 1);
    QCOMPARE(restored[0][0].toList(), QVariantList{1});
    QCOMPARE(bridge.selectedQueueIndex(), 1);
    QTRY_COMPARE(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded));
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));

    // Undoing the same change again is refused where the user sees it.
    bridge.m_queueUndoId = static_cast<quint64>(cleared);
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 10000);
    QVERIFY2(errors[0][0].toString().contains(QStringLiteral("Nothing was undone")),
             qPrintable(errors[0][0].toString()));
    // It changed nothing, so it is a warning about the queue.
    QCOMPARE(errors[0][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryPlayback));
    QCOMPARE(errors[0][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(bridge.queueLength(), 3);

    // The undo left the clear to redo, and the refused undo, which changed
    // nothing, kept it.
    QCOMPARE(bridge.queueRedoKind(), int(BinaryBridgeCodec::QueueUndoCleared));
    const double redo = bridge.queueRedoId();
    QVERIFY(redo != 0.0 && redo != cleared);
    bridge.redoQueueChange();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 0
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoCleared,
                             10000);
    QTRY_COMPARE(bridge.queueRedoId(), 0.0);
    QCOMPARE(errors.count(), 1);

    // Redoing it again is refused as the undo was.
    bridge.m_queueRedoId = static_cast<quint64>(redo);
    bridge.redoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 2, 10000);
    QVERIFY2(errors[1][0].toString().contains(QStringLiteral("Nothing was redone")),
             qPrintable(errors[1][0].toString()));
    QCOMPARE(errors[1][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryPlayback));
    QCOMPARE(errors[1][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(bridge.queueLength(), 0);
    // Leave no queue of removed fixtures to the tests after this one.
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::tagEditorPreviewsRenamesWithoutRenaming() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"first.ac3", "second.ac3"}) {
        const QString path = base + QLatin1Char('/') + QLatin1String(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(QByteArray(128, '\0')), qint64(128));
        paths.push_back(path);
    }
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths(paths));
    QTRY_VERIFY(!editor.loading());
    // Both are named after the same tags.
    for (int row = 0; row < 2; ++row) {
        editor.setCell(row, QStringLiteral("title"), QStringLiteral("Twin"));
        editor.setCell(row, QStringLiteral("trackNo"), QStringLiteral("1"));
    }
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
    editor.selectAllRows();

    QSignalSpy previewed(&editor, &TagEditorController::renamePreviewReady);
    QVERIFY(editor.previewRenameSelectedFiles());
    QVERIFY(!editor.saving());
    QTRY_COMPARE(previewed.size(), 1);
    QVERIFY(previewed[0][1].toString().isEmpty());
    const QVariantList rows = previewed[0][0].toList();
    QCOMPARE(rows.size(), 2);
    const QVariantMap first = rows[0].toMap();
    const QVariantMap second = rows[1].toMap();
    QCOMPARE(first.value(QStringLiteral("oldName")).toString(), QStringLiteral("first.ac3"));
    QVERIFY(first.value(QStringLiteral("ok")).toBool());
    QVERIFY(!first.value(QStringLiteral("unchanged")).toBool());
    QVERIFY2(first.value(QStringLiteral("newName")).toString().contains(QStringLiteral("Twin")),
             qPrintable(first.value(QStringLiteral("newName")).toString()));
    QCOMPARE(second.value(QStringLiteral("newName")), first.value(QStringLiteral("newName")));
    QVERIFY(!second.value(QStringLiteral("ok")).toBool());
    QVERIFY(second.value(QStringLiteral("error")).toString().contains(QStringLiteral("conflicts")));
    // Nothing on disk or in the editor changed.
    for (const QString &path : paths) {
        QVERIFY(QFile::exists(path));
    }
    QCOMPARE(QDir(base).entryList(QDir::Files).size(), 2);
    QCOMPARE(editor.loadedPaths(), paths);
}

namespace {

// A 16-bit mono PCM WAV of `millis` milliseconds of a quiet tone at `path`.
bool writeTestWav(const QString &path, int millis) {
    constexpr quint32 rate = 8000;
    const quint32 frames = rate * static_cast<quint32>(millis) / 1000;
    QByteArray bytes;
    const auto le32 = [&bytes](quint32 value) { putLe<quint32>(bytes, value); };
    const auto le16 = [&bytes](quint16 value) { putLe<quint16>(bytes, value); };
    bytes.append("RIFF");
    le32(36 + frames * 2);
    bytes.append("WAVEfmt ");
    le32(16);
    le16(1);
    le16(1);
    le32(rate);
    le32(rate * 2);
    le16(2);
    le16(16);
    bytes.append("data");
    le32(frames * 2);
    for (quint32 frame = 0; frame < frames; ++frame) {
        putLe<qint16>(bytes, static_cast<qint16>((frame % 16) < 8 ? 800 : -800));
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

} // namespace

void BridgeClientTest::saveQueueAsPlaylistRoundTripsWithoutChangingTheQueue() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = dir.filePath(QStringLiteral("01 – Kesä.wav"));
    const QString b = dir.filePath(QStringLiteral("#two.wav"));
    QVERIFY(writeTestWav(a, 2000));
    QVERIFY(writeTestWav(b, 2000));
    const QStringList queue{b, a, b};
    const QUrl playlist = QUrl::fromLocalFile(dir.filePath(QStringLiteral("Test set ä.m3u8")));
    BridgeClient bridge;
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    bridge.clearQueue();
    bridge.appendPaths(queue);
    QTRY_VERIFY(bridge.queueLength() == 3 && bridge.currentTrackPath() == b);
    bridge.selectQueueIndex(1);
    bridge.setShuffleEnabled(true);
    bridge.togglePlayNext({2});
    QTRY_VERIFY(bridge.selectedQueueIndex() == 1 && bridge.shuffleEnabled() && bridge.playNextCount() == 1);
    // Reading the three two-second tracks advances the queue revision.
    // Wait for their durations before taking the baseline for the save.
    QTRY_COMPARE(bridge.queueDurationText(), QStringLiteral("0:06"));
    const double undo = bridge.queueUndoId();
    const auto revision = bridge.m_queueRevision;
    bridge.saveQueueAsPlaylist(playlist);
    QVERIFY(bridge.savingPlaylist());
    QTRY_VERIFY(!bridge.savingPlaylist());
    QCOMPARE(bridge.m_queueRevision, revision);
    QCOMPARE(bridge.queueUndoId(), undo);
    QCOMPARE(bridge.selectedQueueIndex(), 1);
    QCOMPARE(bridge.currentTrackPath(), b);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));
    QCOMPARE(playNextPlaces(bridge), (QVector<int>{0, 0, 1}));
    QVERIFY(errors.isEmpty());

    // A command still naming the old rows must leave the saved file intact.
    bridge.removeAt(0);
    bridge.saveQueueAsPlaylist(playlist);
    QTRY_VERIFY(!bridge.savingPlaylist());
    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.takeFirst().first().toString().contains(QStringLiteral("queue changed")));
    QTRY_COMPARE(bridge.queueLength(), 2);

    // A bare extension is a hidden file the importer won't recognize as a playlist.
    const QString hidden = dir.filePath(QStringLiteral(".m3u8"));
    bridge.saveQueueAsPlaylist(QUrl::fromLocalFile(hidden));
    QVERIFY(!bridge.savingPlaylist());
    QCOMPARE(errors.size(), 1);
    QVERIFY(!QFile::exists(hidden));
    errors.clear();

    const QString missing = dir.filePath(QStringLiteral("missing/list.m3u8"));
    bridge.saveQueueAsPlaylist(QUrl::fromLocalFile(missing));
    QTRY_VERIFY(!bridge.savingPlaylist());
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.first().at(3).toString(), missing);
    QVERIFY(!errors.first().at(4).toString().isEmpty());

    bridge.setShuffleEnabled(false);
    bridge.clearQueue();
    QTRY_COMPARE(bridge.queueLength(), 0);
    bridge.appendPaths({playlist.toLocalFile()});
    QTRY_COMPARE(bridge.queueLength(), queue.size());
    for (int i = 0; i < queue.size(); ++i) {
        QCOMPARE(bridge.queuePathAt(i), queue[i]);
    }
    bridge.clearQueue();
    QTRY_COMPARE(bridge.queueLength(), 0);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::anUndoOfAClearWhileStoppedKeepsTheStoppedRowOfARepeatedTrack() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString a = base + QStringLiteral("/a.wav");
    const QString b = base + QStringLiteral("/b.wav");
    const QString c = base + QStringLiteral("/c.wav");
    for (const QString &path : {a, b, c}) {
        QVERIFY(writeTestWav(path, 2000));
    }
    const QStringList queue{a, b, a, c};
    // The GStreamer backend, with the fake output CTest sets up. That
    // output plays faster than real time, so nothing here plays: Next
    // while stopped moves the current track without starting it, and each
    // step is checked in a state that holds.
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    bridge.clearQueue();
    bridge.appendPaths(queue);
    // This queue, not one an earlier test left in the saved session.
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 4 && bridge.queuePathAt(1) == b
                                 && bridge.queuePathAt(3) == c && bridge.currentTrackPath() == a,
                             10000);

    // The second A becomes current, then is stopped: the engine keeps A
    // and reports no row, so the queue shows the first A's row.
    bridge.next();
    bridge.next();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.playingQueueIndex() == 2, 10000);
    bridge.stop();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.playingQueueIndex() == 0 && bridge.currentTrackPath() == a,
                             10000);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));
    // B is selected, not played.
    bridge.selectQueueIndex(1);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 1, 10000);

    bridge.clearQueue();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 0
                                 && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoCleared,
                             10000);
    // Cleared while stopped, the engine has no track, nor has the client.
    QTRY_VERIFY_WITH_TIMEOUT(bridge.currentTrackPath().isEmpty() && bridge.currentTrackTitle().isEmpty(), 10000);
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 4, 10000);
    // The second A comes back as the current track, stopped, so Play would
    // start it, and the track after it is C.
    QTRY_VERIFY2_WITH_TIMEOUT(bridge.playingQueueIndex() == 2 && bridge.currentTrackPath() == a,
                              qPrintable(QString::number(bridge.playingQueueIndex()) + QLatin1Char(' ')
                                         + bridge.currentTrackPath()),
                              10000);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));
    QCOMPARE(bridge.selectedQueueIndex(), 1);
    bridge.next();
    QTRY_VERIFY2_WITH_TIMEOUT(bridge.playingQueueIndex() == 3 && bridge.currentTrackPath() == c,
                              qPrintable(QString::number(bridge.playingQueueIndex()) + QLatin1Char(' ')
                                         + bridge.currentTrackPath()),
                              10000);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

// First Play through the GStreamer backend, from an empty, stopped queue:
// whenever the queue tells a playing row, the playback state and the track
// that bindings were last told are the ones it plays, so the queue's amber
// row never comes before the sidebar's track and the status bar's state
// (whatPlaysIsToldWithThePlayingRow).
void BridgeClientTest::firstPlayTellsWhatPlaysWithThePlayingRowThroughTheBackend() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"one.wav", "two.wav", "three.wav"}) {
        paths.push_back(base + QLatin1Char('/') + QLatin1String(name));
        QVERIFY(writeTestWav(paths.back(), 20000));
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    bridge.stop();
    bridge.clearQueue();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 0 && bridge.playbackState() == QStringLiteral("Stopped"),
                             10000);

    QString toldState = bridge.playbackState();
    QString toldPath = bridge.currentTrackPath();
    connect(&bridge, &BridgeClient::playbackChanged, &bridge, [&]() { toldState = bridge.playbackState(); });
    connect(&bridge, &BridgeClient::trackIdentityChanged, &bridge, [&]() { toldPath = bridge.currentTrackPath(); });
    bool playingRowTold = false;
    QStringList apart;
    connect(&bridge, &BridgeClient::queueChanged, &bridge, [&]() {
        if (bridge.playingQueueIndex() < 0 || bridge.playbackState() == QStringLiteral("Stopped")) {
            return;
        }
        playingRowTold = true;
        if (toldState != bridge.playbackState() || toldPath != bridge.currentTrackPath()) {
            apart.push_back(QStringLiteral("row %1 told with \"%2\" and %3 told, \"%4\" and %5 playing")
                                .arg(bridge.playingQueueIndex())
                                .arg(toldState, QFileInfo(toldPath).fileName(), bridge.playbackState(),
                                     QFileInfo(bridge.currentTrackPath()).fileName()));
        }
    });
    bridge.replaceWithPaths(paths);
    QTRY_VERIFY_WITH_TIMEOUT(playingRowTold, 10000);
    QVERIFY2(apart.isEmpty(), qPrintable(apart.join(QStringLiteral("; "))));
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));

    bridge.stop();
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

// Find in Queue through the backend: the rows a query finds, again as the
// queue grows while the query stands, and Enter's jump, which plays the row
// found and leaves the queue as it is.
void BridgeClientTest::findInQueueFindsAndPlaysRowsThroughTheBackend() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QVERIFY(QDir(base).mkdir(QStringLiteral("Live Set")));
    QStringList paths;
    for (const char *name : {"alpha song.wav", "beta.wav", "gamma song.wav", "delta.wav", "epsilon song.wav"}) {
        paths.push_back(base + QStringLiteral("/Live Set/") + QLatin1String(name));
        QVERIFY(writeTestWav(paths.back(), 2000));
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    auto *model = qobject_cast<QueueSearchResultsModel *>(bridge.queueSearchModel());
    QVERIFY(model != nullptr);
    const auto found = [model]() {
        QVector<int> out;
        for (int i = 0; i < model->rowCount(); ++i) out.push_back(model->queueRowAt(i));
        return out;
    };
    bridge.clearQueue();
    bridge.appendPaths(paths.mid(0, 4));
    QTRY_VERIFY_WITH_TIMEOUT(queuePaths(bridge) == paths.mid(0, 4), 10000);

    bridge.setQueueSearchQuery(QStringLiteral("song"));
    QTRY_VERIFY_WITH_TIMEOUT(!bridge.queueSearchBusy() && found() == (QVector<int>{0, 2}), 10000);
    // The file's folder matches, and the folders above it do not, as above
    // a library root.
    bridge.setQueueSearchQuery(QStringLiteral("\"live set\""));
    QTRY_VERIFY_WITH_TIMEOUT(!bridge.queueSearchBusy() && model->rowCount() == 4, 10000);
    bridge.setQueueSearchQuery(QFileInfo(base).fileName());
    QTRY_VERIFY_WITH_TIMEOUT(!bridge.queueSearchBusy(), 10000);
    QCOMPARE(model->rowCount(), 0);
    bridge.setQueueSearchQuery(QStringLiteral("song"));
    QTRY_VERIFY_WITH_TIMEOUT(!bridge.queueSearchBusy() && found() == (QVector<int>{0, 2}), 10000);

    // The queue grows while the query stands: the new row is found too.
    bridge.appendPaths({paths[4]});
    QTRY_VERIFY_WITH_TIMEOUT(found() == (QVector<int>{0, 2, 4}), 10000);

    // Enter on the second result: its row plays, and the queue stays.
    bridge.jumpToQueueRow(model->queueRowAt(1));
    bridge.pause();
    QTRY_VERIFY2_WITH_TIMEOUT(bridge.playingQueueIndex() == 2 && bridge.currentTrackPath() == paths[2]
                                  && bridge.playbackState() == QStringLiteral("Paused"),
                              qPrintable(QStringLiteral("%1 %2 %3").arg(bridge.playingQueueIndex())
                                             .arg(bridge.currentTrackPath(), bridge.playbackState())),
                              10000);
    QCOMPARE(queuePaths(bridge), paths);

    bridge.setQueueSearchQuery(QString());
    QCOMPARE(model->rowCount(), 0);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));
    bridge.stop();
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::movedRowsGoBackThroughTheBackendAndAreSelected() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.wav", "b.wav", "c.wav", "d.wav"}) {
        paths.push_back(base + QLatin1Char('/') + QLatin1String(name));
        QVERIFY(writeTestWav(paths.back(), 2000));
    }
    // The GStreamer backend, with the fake output CTest sets up. Nothing
    // plays, as in the test above: the current track stays while stopped.
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    QSignalSpy restored(&bridge, &BridgeClient::queueUndoRestored);
    const auto rows = [&bridge]() {
        QStringList out;
        for (int row = 0; row < bridge.queueLength(); ++row) {
            out.push_back(bridge.queuePathAt(row));
        }
        return out;
    };
    bridge.clearQueue();
    bridge.appendPaths(paths);
    // This queue, not one an earlier test left in the saved session.
    QTRY_VERIFY_WITH_TIMEOUT(rows() == paths && bridge.currentTrackPath() == paths[0], 10000);
    bridge.selectQueueIndex(1);
    QCOMPARE(bridge.selectedQueueIndex(), 1);

    // The selected B and the current A follow their rows.
    bridge.moveQueueRows(QVariantList{0, 2}, 4);
    const QStringList moved{paths[1], paths[3], paths[0], paths[2]};
    QTRY_VERIFY2_WITH_TIMEOUT(rows() == moved
                                  && bridge.queueUndoKind() == BinaryBridgeCodec::QueueUndoMoved,
                              qPrintable(errors.isEmpty() ? rows().join(QLatin1Char(' '))
                                                          : errors.first().first().toString()),
                              10000);
    QVERIFY(bridge.queueUndoId() > 0);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 0, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.playingQueueIndex(), 2, 10000);

    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(rows(), paths, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(restored.count(), 1, 10000);
    QCOMPARE(restored[0][0].toList(), (QVariantList{0, 2}));
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueUndoKind(), int(BinaryBridgeCodec::QueueUndoAdded), 10000);
    QCOMPARE(bridge.selectedQueueIndex(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.playingQueueIndex(), 0, 10000);
    QCOMPARE(bridge.currentTrackPath(), paths[0]);
    // The engine has its rows back too: the track after A is B again.
    bridge.next();
    QTRY_VERIFY_WITH_TIMEOUT(bridge.playingQueueIndex() == 1 && bridge.currentTrackPath() == paths[1],
                             10000);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));
    QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

// A search whose every request failed says so apart from finding nothing
// (the dialog showed both alike): itunesArtworkFailed, with the system's
// words in itunesArtworkErrorText and the sentence in the status text. A
// new search, one that cannot start, and closing clear it.
void BridgeClientTest::aFailedArtworkSearchSaysSoApartFromFindingNothing() {
    BridgeClient client;
    isolateBridgeClient(client);
    // The search must not reach the network: every request fails at once.
    client.m_itunesArtworkNetwork->setProxy(
        QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 9));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("a.flac"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
    }
    const auto playing = [&path](const QString &album) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.playback.present = true;
        snapshot.playback.state = 1;
        snapshot.playback.currentPath = path;
        snapshot.metadata.present = true;
        snapshot.metadata.sourcePath = path;
        snapshot.metadata.title = QStringLiteral("Song");
        snapshot.metadata.artist = QStringLiteral("Artist");
        snapshot.metadata.album = album;
        return snapshot;
    };
    QVERIFY(client.processBinarySnapshot(playing(QStringLiteral("Album"))));
    QVERIFY(!client.itunesArtworkFailed());

    client.searchCurrentTrackArtworkSuggestions();
    QVERIFY(client.itunesArtworkLoading());
    QVERIFY(!client.itunesArtworkFailed());
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    QVERIFY(client.itunesArtworkResults().isEmpty());
    QVERIFY(client.itunesArtworkFailed());
    const QString error = client.itunesArtworkErrorText();
    // In plain words: the proxy, on a port with nothing behind it, refused.
    QCOMPARE(error, QStringLiteral("The proxy refused the connection."));
    QCOMPARE(client.itunesArtworkStatusText(), QStringLiteral("iTunes search failed: %1").arg(error));

    // A new search starts afresh.
    client.searchCurrentTrackArtworkSuggestions();
    QVERIFY(!client.itunesArtworkFailed());
    QVERIFY(client.itunesArtworkErrorText().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    QVERIFY(client.itunesArtworkFailed());
    // Closing the dialog clears it.
    client.clearItunesArtworkSuggestions();
    QVERIFY(!client.itunesArtworkFailed());
    QVERIFY(client.itunesArtworkErrorText().isEmpty());

    // A search that cannot start is no failure of iTunes.
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    QVERIFY(client.processBinarySnapshot(playing(QString())));
    client.searchCurrentTrackArtworkSuggestions();
    QVERIFY(!client.itunesArtworkLoading());
    QCOMPARE(client.itunesArtworkStatusText(), QStringLiteral("Album and artist metadata are required."));
    QVERIFY(!client.itunesArtworkFailed());
}

void BridgeClientTest::artworkGoesToTheTrackItWasSearchedForAfterPlaybackMovesOn() {
    BridgeClient client;
    isolateBridgeClient(client);
    // The search must not reach the network: every request fails at once.
    client.m_itunesArtworkNetwork->setProxy(
        QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 9));
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    const auto playing = [](const QString &path, const QString &album) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.playback.present = true;
        snapshot.playback.state = 1;
        snapshot.playback.currentPath = path;
        snapshot.metadata.present = true;
        snapshot.metadata.sourcePath = path;
        snapshot.metadata.title = QStringLiteral("Song");
        snapshot.metadata.artist = QStringLiteral("Artist");
        snapshot.metadata.album = album;
        return snapshot;
    };
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = dir.filePath(QStringLiteral("a.flac"));
    const QString b = dir.filePath(QStringLiteral("b.flac"));
    for (const QString &path : {a, b}) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
    }
    QVERIFY(client.processBinarySnapshot(playing(a, QStringLiteral("Album A"))));
    QCOMPARE(client.currentTrackPath(), a);

    // The dialog opens on A and searches for A's album; the file A is now
    // is noted for the backend to compare.
    client.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    QTRY_VERIFY(!client.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString().isEmpty());
    const QString revision = client.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString();
    // A previous search finishing late must not replace this search's revision.
    client.setItunesArtworkRevision(client.m_itunesArtworkGeneration - 1, QStringLiteral("stale"));
    QCOMPARE(client.itunesArtworkTarget().value(QStringLiteral("album")).toString(),
             QStringLiteral("Album A"));
    client.m_itunesArtworkResults = {
        QVariantMap{{QStringLiteral("normalizedPath"), QStringLiteral("/fixture/cache/a.jpg")}}};

    // Playback moves on to B while the user confirms.
    QVERIFY(client.processBinarySnapshot(playing(b, QStringLiteral("Album B"))));
    QCOMPARE(client.currentTrackPath(), b);
    client.applyItunesArtworkSuggestion(0);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent[0], BinaryBridgeCodec::encodeCommandApplyAlbumArt(
                          a, QStringLiteral("/fixture/cache/a.jpg"), revision));
    QCOMPARE(qFromLittleEndian<quint16>(sent[0].constData()), quint16(46));

    // Closing the dialog drops the target with the suggestions.
    client.clearItunesArtworkSuggestions();
    QVERIFY(client.itunesArtworkTarget().isEmpty());
}

void BridgeClientTest::artworkSearchAndApplyUseTheSameNativeTrack() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QVERIFY(QDir(base).mkdir(QStringLiteral("music")));
    const QString twin = base + QStringLiteral("/music/song\uFFFD.flac");
    const QByteArray raw = QFile::encodeName(base) + "/music/song\xff.flac";
    const QString key = TrackPath::fromBytes(raw);
    // Different albums, so only the selected track should get a picture.
    QVERIFY(writeTrack(twin, flacWithComments({QStringLiteral("ALBUM=First")})));
    QCOMPARE(std::rename(QFile::encodeName(twin).constData(), raw.constData()), 0);
    const auto removeRaw = qScopeGuard([&]() { std::remove(raw.constData()); });
    const auto original = flacWithComments({QStringLiteral("ALBUM=Other")});
    QVERIFY(writeTrack(twin, original));
    const QString artwork = base + QStringLiteral("/suggestion.png");
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(artwork));

    BridgeClient bridge;
    bridge.appendPaths({key});
    QTRY_COMPARE(bridge.currentTrackPath(), key);
    QTRY_COMPARE(bridge.currentTrackAlbum(), QStringLiteral("First"));
    // No artist means no network request. Supply the suggested image locally.
    QVERIFY(bridge.currentTrackArtist().isEmpty());
    bridge.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY(bridge.m_itunesArtworkTarget.contains(QStringLiteral("revision")));
    QVERIFY(!bridge.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString().isEmpty());
    bridge.m_itunesArtworkResults = {QVariantMap{{QStringLiteral("normalizedPath"), artwork}}};
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    bridge.applyItunesArtworkSuggestion(0);
    QTRY_VERIFY(!errors.isEmpty() || !bridge.currentTrackCoverPath().isEmpty());
    QVERIFY(errors.isEmpty());
    QCOMPARE(bridge.currentTrackCoverTrackPath(), key);

    QFile updated;
    QVERIFY(updated.open(::open(raw.constData(), O_RDONLY), QIODevice::ReadOnly, QFileDevice::AutoCloseHandle));
    QFile png(artwork);
    QVERIFY(png.open(QIODevice::ReadOnly));
    QVERIFY(updated.readAll().contains(png.readAll()));
    QFile untouched(twin);
    QVERIFY(untouched.open(QIODevice::ReadOnly));
    QCOMPARE(untouched.readAll(), original);
}

void BridgeClientTest::artworkChecksTheSearchTargetBeforeReplacingTheCover_data() {
    QTest::addColumn<QString>("change");
    for (const char *name : {"moved", "track", "cover", "unchanged"}) {
        QTest::newRow(name) << QString::fromLatin1(name);
    }
}

void BridgeClientTest::artworkChecksTheSearchTargetBeforeReplacingTheCover() {
    QFETCH(QString, change);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString track = base + QStringLiteral("/a.flac");
    QByteArray trackBytes = flac_fixture::flacWithComments({QStringLiteral("ALBUM=First")});
    QVERIFY(writeTrack(track, trackBytes));
    // The folder's cover, which applied artwork would replace.
    const QString cover = base + QStringLiteral("/cover.png");
    QImage oldCover(4, 4, QImage::Format_RGB32);
    oldCover.fill(Qt::red);
    QVERIFY(oldCover.save(cover));
    QFile coverFile(cover);
    QVERIFY(coverFile.open(QIODevice::ReadOnly));
    const QByteArray coverBytes = coverFile.readAll();
    coverFile.close();
    QTemporaryDir artworkDir;
    QVERIFY(artworkDir.isValid());
    const QString artwork = artworkDir.filePath(QStringLiteral("suggestion.png"));
    QImage newCover(4, 4, QImage::Format_RGB32);
    newCover.fill(Qt::blue);
    QVERIFY(newCover.save(artwork));

    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);
    bridge.clearQueue();
    bridge.appendPaths({track});
    // The loaded queue makes the track current, without playing it.
    QTRY_COMPARE_WITH_TIMEOUT(bridge.currentTrackPath(), track, 10000);

    bridge.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY(!bridge.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString().isEmpty());
    bridge.m_itunesArtworkResults = {
        QVariantMap{{QStringLiteral("normalizedPath"), artwork}}};
    if (change == QStringLiteral("moved")) {
        QVERIFY(QFile::rename(track, base + QStringLiteral("/a renamed.flac")));
    } else if (change != QStringLiteral("unchanged")) {
        // Replace the inode while preserving both size and exact modification time.
        const bool replaceTrack = change == QStringLiteral("track");
        const QString path = replaceTrack ? track : cover;
        const auto modified = std::filesystem::last_write_time(path.toStdString());
        if (replaceTrack) {
            const auto size = trackBytes.size();
            trackBytes = flac_fixture::flacWithComments({QStringLiteral("ALBUM=Other")});
            QCOMPARE(trackBytes.size(), size);
        }
        // Even a byte-identical new cover is a different file.
        QVERIFY(writeTrack(path, replaceTrack ? trackBytes : coverBytes));
        std::filesystem::last_write_time(path.toStdString(), modified);
    }
    errors.clear();

    bridge.applyItunesArtworkSuggestion(0);
    const auto read = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || read(cover) != coverBytes, 10000);
    if (change == QStringLiteral("unchanged")) {
        QVERIFY(errors.isEmpty());
        QCOMPARE(read(cover), read(artwork));
    } else {
        QCOMPARE(read(cover), coverBytes);
        QVERIFY(!errors.isEmpty());
        const QString reason = change == QStringLiteral("moved")
            ? QStringLiteral("moved, renamed or deleted") : QStringLiteral("changed");
        QVERIFY2(errors[0][0].toString().contains(reason), qPrintable(errors[0][0].toString()));
        QCOMPARE(errors[0][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryLibrary));
    }
    if (change != QStringLiteral("moved")) {
        QCOMPARE(read(track), trackBytes);
    }

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::aConfirmedRenameRunsOnlyThePreviewedRenames() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString x = base + QStringLiteral("/x.ac3");
    const QString y = base + QStringLiteral("/y.ac3");
    for (const QString &path : {x, y}) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(QByteArray(128, '\0')), qint64(128));
    }
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths({x, y}));
    QTRY_VERIFY(!editor.loading());
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("One"));
    editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("1"));
    editor.setCell(1, QStringLiteral("title"), QStringLiteral("Two"));
    editor.setCell(1, QStringLiteral("trackNo"), QStringLiteral("2"));
    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toBool());
    editor.selectAllRows();

    // y's new name is taken by another file, so the preview renames x and
    // says y keeps its name.
    const QString xRenamed = base + QStringLiteral("/01 - One.ac3");
    const QString blocker = base + QStringLiteral("/02 - Two.ac3");
    QFile taken(blocker);
    QVERIFY(taken.open(QIODevice::WriteOnly));
    QCOMPARE(taken.write("not ours"), qint64(8));
    taken.close();
    QSignalSpy previewed(&editor, &TagEditorController::renamePreviewReady);
    QVERIFY(editor.previewRenameSelectedFiles());
    QTRY_COMPARE(previewed.size(), 1);
    const QVariantList rows = previewed[0][0].toList();
    QCOMPARE(rows.size(), 2);
    QVERIFY(rows[0].toMap().value(QStringLiteral("ok")).toBool());
    QCOMPARE(rows[0].toMap().value(QStringLiteral("newPath")).toString(), xRenamed);
    QVERIFY(!rows[1].toMap().value(QStringLiteral("ok")).toBool());
    QCOMPARE(rows[1].toMap().value(QStringLiteral("newPath")).toString(), blocker);

    // The user frees y's new name in a file manager, then confirms.
    QVERIFY(QFile::remove(blocker));
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(editor.renamePreviewedFiles());
    QTRY_COMPARE(renamed.size(), 1);
    QVERIFY2(QFile::exists(xRenamed), qPrintable(editor.statusText() + " " + editor.statusDetails()));
    QVERIFY(!QFile::exists(x));
    // y keeps its name, as the preview said.
    QVERIFY(QFile::exists(y));
    QVERIFY(!QFile::exists(blocker));
    QCOMPARE(QDir(base).entryList(QDir::Files).size(), 2);
}

void BridgeClientTest::aConfirmedRenameChecksThePreviewedSources_data() {
    QTest::addColumn<bool>("replace");
    QTest::newRow("unsaved title") << false;
    QTest::newRow("replaced source") << true;
}

void BridgeClientTest::aConfirmedRenameChecksThePreviewedSources() {
    QFETCH(bool, replace);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QStringList paths{base + QStringLiteral("/x.flac"), base + QStringLiteral("/y.flac")};
    const QStringList targets{base + QStringLiteral("/01 - Edited.flac"), base + QStringLiteral("/02 - Two.flac")};
    QByteArray first = flacWithComments({QStringLiteral("TITLE=One"), QStringLiteral("TRACKNUMBER=1")});
    const QByteArray second = flacWithComments({QStringLiteral("TITLE=Two"), QStringLiteral("TRACKNUMBER=2")});
    QVERIFY(writeTrack(paths[0], first));
    QVERIFY(writeTrack(paths[1], second));
    BridgeClient bridge;
    isolateBridgeClient(bridge);
    TagEditorController editor(&bridge);
    QVERIFY(editor.openForPaths(paths));
    QTRY_VERIFY(!editor.loading());
    QCOMPARE(editor.loadedPaths(), paths);
    editor.setCell(0, QStringLiteral("title"), QStringLiteral("Edited"));
    editor.selectAllRows();
    QSignalSpy previewed(&editor, &TagEditorController::renamePreviewReady);
    QVERIFY(editor.previewRenameSelectedFiles());
    QTRY_COMPARE(previewed.size(), 1);
    const QVariantList rows = previewed[0][0].toList();
    QCOMPARE(rows.size(), 2);
    for (qsizetype i = 0; i < rows.size(); ++i) {
        QVERIFY(rows[i].toMap().value(QStringLiteral("ok")).toBool());
        QCOMPARE(rows[i].toMap().value(QStringLiteral("newPath")).toString(), targets[i]);
    }

    if (replace) {
        first = flacWithComments({QStringLiteral("TITLE=Other"), QStringLiteral("TRACKNUMBER=3")});
        QVERIFY(writeTrack(paths[0], first));
    }
    QSignalSpy renamed(&editor, &TagEditorController::renameFinished);
    QVERIFY(editor.renamePreviewedFiles());
    QTRY_COMPARE(renamed.size(), 1);
    QCOMPARE(editor.statusIsError(), replace);
    if (replace) {
        QVERIFY2(editor.statusText().contains(QStringLiteral("nothing was renamed")), qPrintable(editor.statusText()));
    }
    const QStringList expected = replace ? paths : targets;
    QCOMPARE(editor.loadedPaths(), expected);
    QVERIFY(editor.dirty());
    QCOMPARE(QDir(base).entryList(QDir::Files | QDir::Hidden).size(), 2);
    for (qsizetype i = 0; i < expected.size(); ++i) {
        QFile file(expected[i]);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), i == 0 ? first : second);
    }

    QSignalSpy saved(&editor, &TagEditorController::saveFinished);
    QVERIFY(editor.save());
    QTRY_COMPARE(saved.size(), 1);
    QCOMPARE(saved.first().first().toBool(), !replace);
    QFile file(expected[0]);
    QVERIFY(file.open(QIODevice::ReadOnly));
    if (replace) {
        QCOMPARE(file.readAll(), first);
    } else {
        QVERIFY(file.readAll().contains("TITLE=Edited"));
    }
}

void BridgeClientTest::queueDeltasChangeOnlyTheirRowsWithoutAReset() {
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(5), 3)));
    QCOMPARE(client.m_queueRevision, quint64(1));
    QCOMPARE(client.queueLength(), 5);
    QCOMPARE(client.selectedQueueIndex(), 3);

    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QueueRowSignals rowSignals(model);
    // [0, 1, 2, 3, 4] → insert x at 2 → [0, 1, x, 2, 3, 4] → remove 0
    // → [1, x, 2, 3, 4] → move 4 to 0 → [4, 1, x, 2, 3] → retitle x.
    QVector<BinaryBridgeCodec::DecodedQueueOp> ops{
        queueOp(BinaryBridgeCodec::QueueOpInsert, 2, 0, {queueTrack(QStringLiteral("/music/x.flac"))}),
        queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1),
        queueOp(BinaryBridgeCodec::QueueOpMove, 4, 0),
        queueOp(BinaryBridgeCodec::QueueOpUpdate, 2, 0,
            {queueTrack(QStringLiteral("/music/x.flac"), QStringLiteral("Retitled"))}),
    };
    // The removal before row 3 moved it, and the backend says where.
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(1, 5, 5, ops, 4)));

    QCOMPARE(rowSignals.resets.count(), 0);
    QCOMPARE(rowSignals.inserts.count(), 1);
    QCOMPARE(rowSignals.removes.count(), 1);
    QCOMPARE(rowSignals.moves.count(), 1);
    QCOMPARE(rowSignals.updates.count(), 1);
    QCOMPARE(rowSignals.updates.at(0).at(0).toModelIndex().row(), 2);
    QCOMPARE(queuePaths(client),
        (QStringList{QStringLiteral("/music/4.flac"), QStringLiteral("/music/1.flac"),
            QStringLiteral("/music/x.flac"), QStringLiteral("/music/2.flac"),
            QStringLiteral("/music/3.flac")}));
    QCOMPARE(model->data(model->index(2, 0), QueueRowsModel::TitleRole).toString(),
        QStringLiteral("Retitled"));
    QCOMPARE(client.m_queueRevision, quint64(5));
    QCOMPARE(client.queueLength(), 5);
    QCOMPARE(client.selectedQueueIndex(), 4);
    QVERIFY(!client.m_queueResyncRequested);
}

// The queue's count and totals are told at the end of the poll that changed
// its rows, not with the coalesced snapshotChanged up to 33 ms later: the
// views drew an empty queue's message over its first rows, a cleared list
// without it, and the header's "N tracks · duration" behind the rows, for a
// frame or two. A burst of snapshots in one poll tells them once, and the
// rest of the snapshot is still told on the timer.
void BridgeClientTest::queueCountAndTotalsAreToldInThePollThatChangesTheRows() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QMetaMethod queueChanged = QMetaMethod::fromSignal(&BridgeClient::queueChanged);
    for (const char *name : {"queueLength", "queueDurationText", "playingQueueLengthText"}) {
        const QMetaProperty property =
            client.metaObject()->property(client.metaObject()->indexOfProperty(name));
        QVERIFY2(property.notifySignal() == queueChanged, name);
    }
    client.m_snapshotNotifyTimer.stop();
    client.m_snapshotChangedPending = false;

    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QVERIFY(model != nullptr);
    QSignalSpy told(&client, &BridgeClient::queueChanged);
    QSignalSpy snapshotTold(&client, &BridgeClient::snapshotChanged);
    // The count that bindings have last been told, against the rows a view
    // draws at the end of each poll.
    int toldLength = client.queueLength();
    QString toldDuration = client.queueDurationText();
    connect(&client, &BridgeClient::queueChanged, &client, [&]() {
        toldLength = client.queueLength();
        toldDuration = client.queueDurationText();
    });
    const auto poll = [&client](const QVector<BinaryBridgeCodec::DecodedSnapshot> &snapshots) {
        client.resetPollChanges();
        for (const BinaryBridgeCodec::DecodedSnapshot &snapshot : snapshots) {
            client.processBinarySnapshot(snapshot);
        }
        client.schedulePollChanges();
    };
    const auto withTotal = [](BinaryBridgeCodec::DecodedSnapshot snapshot, double seconds) {
        snapshot.queue.totalDurationSeconds = seconds;
        return snapshot;
    };

    // The first tracks, added to an empty queue.
    poll({withTotal(fullQueueSnapshot(1, numberedPaths(3)), 180.0)});
    QCOMPARE(model->rowCount(), 3);
    QCOMPARE(told.size(), 1);
    QCOMPARE(toldLength, 3);
    QCOMPARE(toldDuration, QStringLiteral("3:00"));
    // The rest of the snapshot waits for the timer, as before.
    QCOMPARE(snapshotTold.size(), 0);
    QVERIFY(client.m_snapshotNotifyTimer.isActive());

    // A burst of additions in one poll is told once, with its last rows.
    QVector<BinaryBridgeCodec::DecodedSnapshot> burst;
    for (int i = 0; i < 4; ++i) {
        burst.push_back(withTotal(
            queueDeltaSnapshot(1 + i, 2 + i, 4 + i,
                {queueOp(BinaryBridgeCodec::QueueOpInsert, 3 + i, 0,
                    {queueTrack(QStringLiteral("/music/burst%1.flac").arg(i))})}),
            240.0 + 60.0 * i));
    }
    poll(burst);
    QCOMPARE(model->rowCount(), 7);
    QCOMPARE(told.size(), 2);
    QCOMPARE(toldLength, 7);
    QCOMPARE(toldDuration, QStringLiteral("7:00"));

    // A move changes neither the count nor the totals, and tells nothing.
    poll({withTotal(queueDeltaSnapshot(5, 6, 7, {queueOp(BinaryBridgeCodec::QueueOpMove, 6, 0)}), 420.0)});
    QCOMPARE(told.size(), 2);

    // Clear Queue.
    poll({queueDeltaSnapshot(6, 7, 0, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 7)})});
    QCOMPARE(model->rowCount(), 0);
    QCOMPARE(told.size(), 3);
    QCOMPARE(toldLength, 0);
    QCOMPARE(toldDuration, QStringLiteral("0:00"));
    QCOMPARE(snapshotTold.size(), 0);
    QTRY_COMPARE(snapshotTold.size(), 1);
}

// The playing row is told at the end of the poll that applied it, with the
// queue's count and totals, not with the queued trackIdentityChanged: rows
// that came with it were made reading the row before it, and drew a frame
// without the playing row's mark (on First Play, the first row; after a
// track put before the playing one, the mark on the row it left). A burst
// tells it once, and trackIdentityChanged with it
// (whatPlaysIsToldWithThePlayingRow).
void BridgeClientTest::playingRowIsToldInThePollThatChangesTheRows() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QMetaProperty property = client.metaObject()->property(
        client.metaObject()->indexOfProperty("playingQueueIndex"));
    QVERIFY(property.notifySignal() == QMetaMethod::fromSignal(&BridgeClient::queueChanged));
    client.m_snapshotNotifyTimer.stop();
    client.m_snapshotChangedPending = false;

    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QVERIFY(model != nullptr);
    QSignalSpy told(&client, &BridgeClient::queueChanged);
    QSignalSpy identityTold(&client, &BridgeClient::trackIdentityChanged);
    // The playing row bindings have last been told.
    int toldPlaying = client.playingQueueIndex();
    connect(&client, &BridgeClient::queueChanged, &client, [&]() {
        toldPlaying = client.playingQueueIndex();
    });
    const auto poll = [&client](const QVector<BinaryBridgeCodec::DecodedSnapshot> &snapshots) {
        client.resetPollChanges();
        for (const BinaryBridgeCodec::DecodedSnapshot &snapshot : snapshots) {
            client.processBinarySnapshot(snapshot);
        }
        client.schedulePollChanges();
    };
    const auto playing = [](BinaryBridgeCodec::DecodedSnapshot snapshot, int index, const QString &path) {
        snapshot.playback.present = true;
        snapshot.playback.state = 1;
        snapshot.playback.currentQueueIndex = index;
        snapshot.playback.currentPath = path;
        snapshot.playback.trackToken = 1;
        return snapshot;
    };
    const QStringList paths = numberedPaths(3);

    // First Play: the rows and their playing row in one snapshot.
    poll({playing(fullQueueSnapshot(1, paths), 0, paths[0])});
    QCOMPARE(model->rowCount(), 3);
    QCOMPARE(told.size(), 1);
    QCOMPARE(toldPlaying, 0);
    QCOMPARE(identityTold.size(), 1);

    // A track put before the playing one: the playing row moves down with
    // the rows, in the same poll.
    poll({playing(queueDeltaSnapshot(1, 2, 4,
                      {queueOp(BinaryBridgeCodec::QueueOpInsert, 0, 0,
                               {queueTrack(QStringLiteral("/music/first.flac"))})}),
                  1, paths[0])});
    QCOMPARE(model->rowCount(), 4);
    QCOMPARE(told.size(), 2);
    QCOMPARE(toldPlaying, 1);

    // The next track, in a burst of snapshots: told once, with the last.
    poll({playing(BinaryBridgeCodec::DecodedSnapshot{}, 2, paths[1]),
          playing(BinaryBridgeCodec::DecodedSnapshot{}, 3, paths[2])});
    QCOMPARE(told.size(), 3);
    QCOMPARE(toldPlaying, 3);

    // A poll that leaves the playing row tells nothing.
    poll({playing(BinaryBridgeCodec::DecodedSnapshot{}, 3, paths[2])});
    QCOMPARE(told.size(), 3);
}

// On First Play, the poll that brings the rows and their playing row also
// says what plays: the playback, the track and its tags are told before the
// queue, in the same pass, so that the queue's amber row, the sidebar's
// track and the status bar's "Playing" come in one frame (the queue's
// amber came while the sidebar still said "Nothing playing" and the status
// bar nothing, a pass or two before them). Each is told once, in the
// scheduled calls' order: the playback before the track, as the stopped
// track's spectrogram reset compares the track before the identity handler
// records it.
void BridgeClientTest::whatPlaysIsToldWithThePlayingRow() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_snapshotNotifyTimer.stop();
    client.m_snapshotChangedPending = false;
    QSignalSpy playbackTold(&client, &BridgeClient::playbackChanged);
    QSignalSpy identityTold(&client, &BridgeClient::trackIdentityChanged);
    QSignalSpy metadataTold(&client, &BridgeClient::trackMetadataChanged);
    QSignalSpy queueTold(&client, &BridgeClient::queueChanged);
    // The saved channel view must reach the plot by the time the track's
    // metadata does, or the first frame labels a stereo track "Mixed".
    const auto *meta = client.metaObject();
    QSignalSpy viewTold(&client, meta->property(meta->indexOfProperty("spectrogramViewMode")).notifySignal());
    bool viewKnownAtMetadata = false;
    connect(&client, &BridgeClient::trackMetadataChanged, &client, [&]() {
        viewKnownAtMetadata = !viewTold.isEmpty() && client.spectrogramViewMode() == 1;
    });
    // What a binding that the queue's signal re-evaluates finds the other
    // regions told.
    struct Seen {
        qsizetype playback = -1;
        qsizetype identity = -1;
        qsizetype metadata = -1;
        QString state;
        QString path;
        QString title;
    } seen;
    connect(&client, &BridgeClient::queueChanged, &client, [&]() {
        seen = {playbackTold.size(), identityTold.size(), metadataTold.size(),
                client.playbackState(), client.currentTrackPath(), client.currentTrackTitle()};
    });
    QStringList told;
    connect(&client, &BridgeClient::playbackChanged, &client, [&]() { told.append(QStringLiteral("playback")); });
    connect(&client, &BridgeClient::trackIdentityChanged, &client, [&]() { told.append(QStringLiteral("identity")); });
    connect(&client, &BridgeClient::trackMetadataChanged, &client, [&]() { told.append(QStringLiteral("metadata")); });
    connect(&client, &BridgeClient::queueChanged, &client, [&]() { told.append(QStringLiteral("queue")); });
    const QStringList paths = numberedPaths(3);
    BinaryBridgeCodec::DecodedSnapshot snapshot = fullQueueSnapshot(1, paths);
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentQueueIndex = 0;
    snapshot.playback.currentPath = paths[0];
    snapshot.playback.trackToken = 1;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = paths[0];
    snapshot.metadata.title = QStringLiteral("First");
    snapshot.metadata.channels = 2;
    snapshot.settings.present = true;
    snapshot.settings.spectrogramViewMode = 1;

    client.resetPollChanges();
    client.processBinarySnapshot(snapshot);
    client.schedulePollChanges();
    QCOMPARE(queueTold.size(), 1);
    QCOMPARE(seen.playback, 1);
    QCOMPARE(seen.identity, 1);
    QCOMPARE(seen.metadata, 1);
    QVERIFY(viewKnownAtMetadata);
    QCOMPARE(seen.state, QStringLiteral("Playing"));
    QCOMPARE(seen.path, paths[0]);
    QCOMPARE(seen.title, QStringLiteral("First"));
    QCOMPARE(told, (QStringList{QStringLiteral("playback"), QStringLiteral("identity"),
                                QStringLiteral("metadata"), QStringLiteral("queue")}));
    // The scheduled calls find them told.
    QCoreApplication::processEvents();
    QCOMPARE(playbackTold.size(), 1);
    QCOMPARE(identityTold.size(), 1);
    QCOMPARE(metadataTold.size(), 1);

    // A poll that changes what plays but not the queue still tells it on
    // the schedule.
    BinaryBridgeCodec::DecodedSnapshot paused;
    paused.playback = snapshot.playback;
    paused.playback.state = 2;
    client.resetPollChanges();
    client.processBinarySnapshot(paused);
    client.schedulePollChanges();
    QCOMPARE(queueTold.size(), 1);
    QCOMPARE(playbackTold.size(), 1);
    QTRY_COMPARE(playbackTold.size(), 2);
    QCOMPARE(client.playbackState(), QStringLiteral("Paused"));
}

void BridgeClientTest::queueRowRangeMovesDecodeAndMoveTheirRowsOnce() {
    QByteArray full;
    putQueueHeader(full, BinaryBridgeCodec::QueueFull, 1, 6);
    for (const QString &path : numberedPaths(6)) {
        putQueueRow(full, path, QStringLiteral("Track"));
    }
    // Rows 1 and 2 go after row 4, as the relay sends a move of rows.
    QByteArray delta;
    putQueueHeader(delta, BinaryBridgeCodec::QueueDelta, 2, 6);
    putLe<quint64>(delta, 1);
    putLe<quint32>(delta, 1);
    putLe<quint8>(delta, BinaryBridgeCodec::QueueOpMoveRows);
    putLe<quint32>(delta, 1);
    putLe<quint32>(delta, 2);
    putLe<quint32>(delta, 3);
    BinaryBridgeCodec::DecodedSnapshot decodedFull;
    BinaryBridgeCodec::DecodedSnapshot decodedDelta;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(full), &decodedFull, &error),
        qPrintable(error));
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(delta), &decodedDelta, &error),
        qPrintable(error));
    QCOMPARE(decodedDelta.queue.ops.size(), 1);
    QCOMPARE(decodedDelta.queue.ops.at(0).count, 2);
    QCOMPARE(decodedDelta.queue.ops.at(0).to, 3);

    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(decodedFull));
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QueueRowSignals rowSignals(model);
    QVERIFY(client.processBinarySnapshot(decodedDelta));
    QCOMPARE(rowSignals.resets.count(), 0);
    QCOMPARE(rowSignals.moves.count(), 1);
    const QStringList paths = numberedPaths(6);
    QCOMPARE(queuePaths(client),
        (QStringList{paths[0], paths[3], paths[4], paths[1], paths[2], paths[5]}));
    QCOMPARE(client.m_queueRevision, quint64(2));

    // A move past the rows leaves them alone and asks for the whole queue.
    QVERIFY(!model->moveRows(5, 2, 0));
    QVERIFY(!model->moveRows(0, 2, 5));
    QVERIFY(model->moveRows(0, 6, 0));
    QCOMPARE(rowSignals.moves.count(), 1);
}

void BridgeClientTest::movedQueueRowsTravelAsOneCommandWithTheRustLayout() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(12, numberedPaths(6))));
    sent.clear();

    // Rows the queue lacks and repeats are left out; the rest go in order.
    client.moveQueueRows(QVariantList{3, 0, 3, 99}, 4);
    client.shiftQueueRows(QVariantList{5, 1, 2}, -1);
    client.shiftQueueRows(QVariantList{2}, 1);
    client.moveQueueRows(QVariantList{1}, 99);
    client.moveQueueRows(QVariantList{99}, 0);
    client.shiftQueueRows(QVariantList{}, 1);
    QCOMPARE(sent.size(), 4);
    // As the Rust tests of command 70 read it.
    const auto expected = [](quint8 how, quint32 at, const QList<quint32> &rows) {
        QByteArray payload;
        putLe<quint64>(payload, 12);
        putLe<quint8>(payload, how);
        putLe<quint32>(payload, at);
        putLe<quint32>(payload, static_cast<quint32>(rows.size()));
        for (quint32 row : rows) {
            putLe<quint32>(payload, row);
        }
        QByteArray command;
        putLe<quint16>(command, 70);
        putLe<quint32>(command, static_cast<quint32>(payload.size()));
        return command + payload;
    };
    QCOMPARE(sent.at(0), expected(0, 4, {0, 3}));
    QCOMPARE(sent.at(1), expected(1, 0, {1, 2, 5}));
    QCOMPARE(sent.at(2), expected(2, 0, {2}));
    // Past the last row is after it.
    QCOMPARE(sent.at(3), expected(0, 6, {1}));
}

void BridgeClientTest::libraryItemsTravelAsOneCommandWithTheRustLayout() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(33, numberedPaths(4))));
    sent.clear();

    using Item = BinaryBridgeCodec::LibraryQueueItem;
    Item paths;
    paths.paths = {QStringLiteral("/music/a.flac"), QStringLiteral("/music/b.flac")};
    Item artist;
    artist.kind = Item::Artist;
    artist.value = QStringLiteral("artist|/music|Artist");
    Item root;
    root.kind = Item::Root;
    root.value = QStringLiteral("/music");
    Item album;
    album.kind = Item::Album;
    album.value = QStringLiteral("artist|/music|Artist");
    album.album = QStringLiteral("Album");
    Item empty;
    const BinaryBridgeCodec::LibraryQueueItems items{paths, empty, artist, root, album};
    client.insertLibraryItems(QVariant::fromValue(items), 2);
    client.playLibraryItems(QVariant::fromValue(items));
    client.appendLibraryItems(QVariant::fromValue(items));
    // An insertion after the last row is an append.
    client.insertLibraryItems(QVariant::fromValue(items), 4);
    client.insertPaths(QStringList{QStringLiteral("/music/dropped")}, 1);
    // Play Next appends, marked, rows of the library or of search.
    client.playNextLibraryItems(QVariant::fromValue(items));
    client.playNextTrack(QStringLiteral("/music/a.flac"));
    client.playNextAlbumByKey(QStringLiteral("artist|/music|Artist"), QStringLiteral("Album"));
    client.playNextArtistByName(QStringLiteral("Artist"));
    // Nothing to queue sends nothing.
    client.playLibraryItems(QVariant::fromValue(BinaryBridgeCodec::LibraryQueueItems{empty}));
    client.playLibraryItems(QVariant());
    client.playNextTrack(QString());
    client.playNextAlbumByKey(QStringLiteral("Artist"), QStringLiteral(" "));
    client.playNextArtistByName(QString());
    QCOMPARE(sent.size(), 9);
    // As the Rust tests of command 69 read it.
    const auto expected = [](quint8 placement, quint32 at, const QList<Item> &rows) {
        QByteArray payload;
        putLe<quint8>(payload, placement);
        putLe<quint64>(payload, 33);
        putLe<quint32>(payload, at);
        putLe<quint32>(payload, static_cast<quint32>(rows.size()));
        for (const Item &row : rows) {
            putLe<quint8>(payload, row.kind);
            if (row.kind == Item::Paths) {
                putLe<quint32>(payload, static_cast<quint32>(row.paths.size()));
                for (const QString &path : row.paths) {
                    putString(payload, path);
                }
            } else {
                putString(payload, row.value);
                if (row.kind == Item::Album) {
                    putString(payload, row.album);
                }
            }
        }
        QByteArray command;
        putLe<quint16>(command, 69);
        putLe<quint32>(command, static_cast<quint32>(payload.size()));
        return command + payload;
    };
    QCOMPARE(sent.at(0), expected(2, 2, {paths, artist, root, album}));
    QCOMPARE(sent.at(1), expected(1, 0, {paths, artist, root, album}));
    QCOMPARE(sent.at(2), expected(0, 0, {paths, artist, root, album}));
    QCOMPARE(sent.at(3), expected(0, 0, {paths, artist, root, album}));
    Item dropped;
    dropped.paths = {QStringLiteral("/music/dropped")};
    QCOMPARE(sent.at(4), expected(2, 1, {dropped}));
    QCOMPARE(sent.at(5), expected(3, 0, {paths, artist, root, album}));
    Item track;
    track.paths = {QStringLiteral("/music/a.flac")};
    QCOMPARE(sent.at(6), expected(3, 0, {track}));
    QCOMPARE(sent.at(7), expected(3, 0, {album}));
    Item artistByName;
    artistByName.kind = Item::Artist;
    artistByName.value = QStringLiteral("Artist");
    QCOMPARE(sent.at(8), expected(3, 0, {artistByName}));
    QCOMPARE(errors.count(), 0);

    // Rows over the command bound are refused whole, and the user is told.
    Item huge;
    huge.paths = QStringList(9, QLatin1Char('/') + QString(1024 * 1024, QLatin1Char('a')));
    client.playLibraryItems(QVariant::fromValue(BinaryBridgeCodec::LibraryQueueItems{huge}));
    QCOMPARE(sent.size(), 9);
    QCOMPARE(errors.count(), 1);
    QVERIFY(errors.at(0).at(0).toString().contains(QStringLiteral("The queue was not changed")));
}

void BridgeClientTest::aMissedQueueRevisionAsksForTheWholeQueueOnce() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<quint16> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(qFromLittleEndian<quint16>(payload.constData()));
        return true;
    };
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(3))));
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QueueRowSignals rowSignals(model);

    // The client's rows are at revision 1; a delta from revision 2 means
    // it missed one. Its rows stay as they are, and it asks once.
    const auto missed = queueDeltaSnapshot(
        2, 3, 2, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)});
    client.processBinarySnapshot(missed);
    client.processBinarySnapshot(missed);
    BinaryBridgeCodec::DecodedSnapshot lost;
    lost.queue.present = true;
    lost.queue.kind = BinaryBridgeCodec::QueueResync;
    client.processBinarySnapshot(lost);
    QCOMPARE(sent, (QList<quint16>{BinaryBridgeCodec::CmdRequestSnapshot}));
    QCOMPARE(queuePaths(client), numberedPaths(3));
    QCOMPARE(client.m_queueRevision, quint64(1));
    QCOMPARE(rowSignals.removes.count(), 0);

    // The whole queue settles it, and deltas apply again.
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(4, numberedPaths(2))));
    QVERIFY(!client.m_queueResyncRequested);
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(
        4, 5, 1, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)})));
    QCOMPARE(queuePaths(client), (QStringList{QStringLiteral("/music/1.flac")}));
    QCOMPARE(client.m_queueRevision, quint64(5));

    // Operations that do not fit the rows leave them at no revision.
    client.processBinarySnapshot(queueDeltaSnapshot(
        5, 6, 0, {queueOp(BinaryBridgeCodec::QueueOpRemove, 3, 1)}));
    QCOMPARE(client.m_queueRevision, quint64(0));
    QCOMPARE(sent.count(BinaryBridgeCodec::CmdRequestSnapshot), 2);
}

void BridgeClientTest::rowCommandsCarryTheQueueRevision() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(42, numberedPaths(4))));

    client.playAt(1);
    client.selectQueueIndex(2);
    client.removeAt(3);
    client.moveQueue(0, 2);
    client.removeIndices({QVariant(1), QVariant(3)});
    QCOMPARE(sent.size(), 5);
    const QList<quint16> ids{BinaryBridgeCodec::CmdPlayAt, BinaryBridgeCodec::CmdSelectQueue,
        BinaryBridgeCodec::CmdRemoveAt, BinaryBridgeCodec::CmdMoveQueue,
        BinaryBridgeCodec::CmdRemoveMany};
    for (int i = 0; i < sent.size(); ++i) {
        const QByteArray &command = sent.at(i);
        QCOMPARE(qFromLittleEndian<quint16>(command.constData()), ids.at(i));
        QCOMPARE(qFromLittleEndian<quint64>(command.constData() + 6), quint64(42));
    }
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(0).constData() + 14), quint32(1));
    QCOMPARE(qFromLittleEndian<quint64>(sent.at(1).constData() + 14), quint64(1));
    QCOMPARE(qFromLittleEndian<qint32>(sent.at(1).constData() + 22), qint32(2));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(2).constData() + 14), quint32(3));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(3).constData() + 14), quint32(0));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(3).constData() + 18), quint32(2));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(4).constData() + 14), quint32(2));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(4).constData() + 18), quint32(3));
    QCOMPARE(qFromLittleEndian<quint32>(sent.at(4).constData() + 22), quint32(1));
}

void BridgeClientTest::aLargeQueueEditDecodesOnlyTheChangedRows() {
    constexpr int kRows = 10000;
    QByteArray full;
    putQueueHeader(full, BinaryBridgeCodec::QueueFull, 1, kRows);
    for (int index = 0; index < kRows; ++index) {
        putQueueRow(full, QStringLiteral("/music/%1.flac").arg(index), QStringLiteral("Track"));
    }
    QByteArray delta;
    putQueueHeader(delta, BinaryBridgeCodec::QueueDelta, 2, kRows);
    putLe<quint64>(delta, 1);
    putLe<quint32>(delta, 1);
    putLe<quint8>(delta, BinaryBridgeCodec::QueueOpUpdate);
    putLe<quint32>(delta, 7777);
    putQueueRow(delta, QStringLiteral("/music/7777.flac"), QStringLiteral("Tagged"));

    BinaryBridgeCodec::DecodedSnapshot decodedFull;
    BinaryBridgeCodec::DecodedSnapshot decodedDelta;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(full), &decodedFull, &error),
        qPrintable(error));
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(delta), &decodedDelta, &error),
        qPrintable(error));
    QCOMPARE(decodedFull.queue.tracks.size(), kRows);
    // The edit decodes one row, not ten thousand.
    QVERIFY(decodedDelta.queue.tracks.isEmpty());
    QCOMPARE(decodedDelta.queue.ops.size(), 1);
    QCOMPARE(decodedDelta.queue.ops.at(0).tracks.size(), 1);
    QVERIFY2(delta.size() < 150, qPrintable(QString::number(delta.size())));
    QVERIFY(full.size() > kRows * 40);

    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(decodedFull));
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QueueRowSignals rowSignals(model);
    QVERIFY(client.processBinarySnapshot(decodedDelta));
    QCOMPARE(rowSignals.resets.count(), 0);
    QCOMPARE(rowSignals.updates.count(), 1);
    QCOMPARE(model->data(model->index(7777, 0), QueueRowsModel::TitleRole).toString(),
        QStringLiteral("Tagged"));
    QCOMPARE(client.queueLength(), kRows);

    // A truncated or overlong section is refused, not misread.
    BinaryBridgeCodec::DecodedSnapshot refused;
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        queuePacket(delta.left(delta.size() - 1)), &refused, &error));
    QByteArray overlong = delta;
    qToLittleEndian<quint32>(1000000, overlong.data() + 45);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(overlong), &refused, &error));
}

namespace {

// A packet with the whole queue of `count` rows at `revision`, titled
// "<revision>:<row>".
QByteArray fullQueuePacket(quint64 revision, int count) {
    QByteArray section;
    putQueueHeader(section, BinaryBridgeCodec::QueueFull, revision, static_cast<quint32>(count));
    for (int index = 0; index < count; ++index) {
        putQueueRow(section, QStringLiteral("/music/%1.flac").arg(index),
                    QStringLiteral("%1:%2").arg(revision).arg(index));
    }
    return queuePacket(section);
}

// A packet that inserts `count` rows at `at` into the rows of revision
// `base`, which then has `len` rows.
QByteArray insertQueuePacket(quint64 base, quint64 revision, int len, int at, int count) {
    QByteArray section;
    putQueueHeader(section, BinaryBridgeCodec::QueueDelta, revision, static_cast<quint32>(len));
    putLe<quint64>(section, base);
    putLe<quint32>(section, 1);
    putLe<quint8>(section, BinaryBridgeCodec::QueueOpInsert);
    putLe<quint32>(section, static_cast<quint32>(at));
    putLe<quint32>(section, static_cast<quint32>(count));
    for (int index = 0; index < count; ++index) {
        putQueueRow(section, QStringLiteral("/inserted/%1.flac").arg(index),
                    QStringLiteral("inserted %1").arg(index));
    }
    return queuePacket(section);
}

// Takes the worker's results until `count` arrived or it has none pending.
std::vector<QueueSnapshotWorker::Result> takeResults(QueueSnapshotWorker &worker, int count) {
    std::vector<QueueSnapshotWorker::Result> results;
    QElapsedTimer timer;
    timer.start();
    while (static_cast<int>(results.size()) < count && worker.pendingCount() > 0
           && timer.elapsed() < 10000) {
        for (auto &result : worker.takeReady()) {
            results.push_back(std::move(result));
        }
        QTest::qWait(1);
    }
    return results;
}

QVector<QueueRowData> numberedRows(int count) {
    QVector<QueueRowData> rows;
    rows.reserve(count);
    for (int index = 0; index < count; ++index) {
        QueueRowData row;
        row.title = QStringLiteral("Row %1").arg(index);
        row.path = QStringLiteral("/music/%1.flac").arg(index);
        rows.push_back(std::move(row));
    }
    return rows;
}

} // namespace

void BridgeClientTest::snapshotWorkerDecodesPacketsInTheirOrder() {
    std::atomic<int> readyCalls{0};
    QueueSnapshotWorker worker([&readyCalls]() { readyCalls.fetch_add(1); });
    // A large packet first, which takes longest, then small ones.
    worker.submit(fullQueuePacket(1, 5000));
    worker.submit(fullQueuePacket(2, 3));
    worker.submit(insertQueuePacket(2, 3, 5, 1, 2));
    QByteArray broken = fullQueuePacket(4, 2);
    broken.chop(1);
    worker.submit(broken);
    QCOMPARE(worker.pendingCount(), 4);

    const std::vector<QueueSnapshotWorker::Result> results = takeResults(worker, 4);
    QCOMPARE(results.size(), std::size_t(4));
    QCOMPARE(worker.pendingCount(), 0);
    QTRY_COMPARE(readyCalls.load(), 4);
    QVERIFY(results[0].ok && results[1].ok && results[2].ok);
    QCOMPARE(results[0].snapshot.queue.revision, quint64(1));
    QCOMPARE(results[1].snapshot.queue.revision, quint64(2));
    QCOMPARE(results[2].snapshot.queue.revision, quint64(3));
    // The rows come made, and the decoded tracks they replace are gone.
    QVERIFY(results[0].rows.prepared);
    QCOMPARE(results[0].rows.rows.size(), 5000);
    QVERIFY(results[0].snapshot.queue.tracks.isEmpty());
    QCOMPARE(results[0].rows.rows.at(4999).title, QStringLiteral("1:4999"));
    QCOMPARE(results[0].rows.rows.at(4999).lengthText, QStringLiteral("1:00"));
    QCOMPARE(results[2].rows.opRows.size(), 1);
    QCOMPARE(results[2].rows.opRows.at(0).size(), 2);
    QVERIFY(results[2].snapshot.queue.ops.at(0).tracks.isEmpty());
    // A packet that does not decode says why, in its place.
    QVERIFY(!results[3].ok);
    QVERIFY(!results[3].error.isEmpty());
}

void BridgeClientTest::snapshotWorkerDropsPacketsOfAnEarlierGeneration() {
    QueueSnapshotWorker worker([]() {});
    for (quint64 revision = 1; revision <= 4; ++revision) {
        worker.submit(fullQueuePacket(revision, 2000));
    }
    const quint64 before = worker.generation();
    // Whether those are decoded, being decoded or done, none comes out now.
    worker.invalidate();
    QCOMPARE(worker.generation(), before + 1);
    QCOMPARE(worker.pendingCount(), 0);
    worker.submit(fullQueuePacket(5, 3));
    const std::vector<QueueSnapshotWorker::Result> results = takeResults(worker, 1);
    QCOMPARE(results.size(), std::size_t(1));
    QCOMPARE(results[0].snapshot.queue.revision, quint64(5));
    QCOMPARE(results[0].generation, before + 1);
    // Nothing of the earlier generation turns up later either.
    QTest::qWait(50);
    QVERIFY(worker.takeReady().empty());

    // A stopped worker takes no more packets, and frees rows where they go.
    worker.stop();
    worker.submit(fullQueuePacket(6, 3));
    QCOMPARE(worker.pendingCount(), 0);
    worker.release(numberedRows(QueueRowsModel::kReleaseThreshold));
    QVERIFY(worker.takeReady().empty());
}

void BridgeClientTest::droppedQueueRowsAreFreedOnTheWorker() {
    QueueSnapshotWorker worker([]() {});
    std::mutex mutex;
    std::vector<std::pair<std::thread::id, qsizetype>> freed;
    worker.setReleaseObserver([&](qsizetype count) {
        std::lock_guard<std::mutex> lock(mutex);
        freed.emplace_back(std::this_thread::get_id(), count);
    });
    const auto freedCounts = [&]() {
        std::lock_guard<std::mutex> lock(mutex);
        QList<qsizetype> counts;
        for (const auto &entry : freed) {
            counts.push_back(entry.second);
        }
        return counts;
    };
    QueueRowsModel model;
    model.setRowReleaser([&worker](QVector<QueueRowData> &&rows) {
        worker.release(std::move(rows));
    });
    constexpr int kRows = 4000;
    model.setRows(numberedRows(kRows));
    QCOMPARE(model.rowCount(), kRows);
    QVERIFY(freedCounts().isEmpty());

    // Replacing the rows frees the old ones on the worker.
    QVector<QueueRowData> replacement = numberedRows(kRows + 1);
    replacement[0].title = QStringLiteral("Replacement");
    QVERIFY(model.setRows(std::move(replacement)));
    QTRY_COMPARE(freedCounts(), (QList<qsizetype>{kRows}));
    // The model's rows are its own, whole, after the old ones went.
    QCOMPARE(model.rowAt(0)->title, QStringLiteral("Replacement"));
    QCOMPARE(model.rowAt(kRows)->path, QStringLiteral("/music/%1.flac").arg(kRows));

    // So does a long removal, while the rest stay as they were.
    QVERIFY(model.removeRowsAt(1, kRows - 1));
    QTRY_COMPARE(freedCounts(), (QList<qsizetype>{kRows, kRows - 1}));
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(model.rowAt(0)->title, QStringLiteral("Replacement"));
    QCOMPARE(model.rowAt(1)->title, QStringLiteral("Row %1").arg(kRows));
    QCOMPARE(model.data(model.index(1, 0), QueueRowsModel::PathRole).toString(),
             QStringLiteral("/music/%1.flac").arg(kRows));

    // A few rows are freed where they are dropped.
    QVERIFY(model.removeRowsAt(0, 1));
    QVERIFY(model.setRows({}));
    QTest::qWait(20);
    QCOMPARE(freedCounts().size(), 2);
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto &entry : freed) {
            QVERIFY(entry.first == worker.threadId());
            QVERIFY(entry.first != std::this_thread::get_id());
        }
    }

    // A value the model handed out stays valid after its row is freed.
    model.setRows(numberedRows(kRows));
    const QString kept = model.data(model.index(7, 0), QueueRowsModel::TitleRole).toString();
    QVERIFY(model.setRows(numberedRows(1)));
    QTRY_COMPARE(freedCounts().size(), 3);
    QCOMPARE(kept, QStringLiteral("Row 7"));
}

void BridgeClientTest::largeSnapshotsApplyFromTheWorkerInOrder() {
    BridgeClient client;
    isolateBridgeClient(client);
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QSignalSpy snapshotChanged(&client, &BridgeClient::snapshotChanged);
    constexpr int kRows = 6000;
    const QByteArray full = fullQueuePacket(1, kRows);
    QVERIFY(full.size() >= QueueSnapshotWorker::kMinPacketBytes);
    const QByteArray insert = insertQueuePacket(1, 2, kRows + 2, 0, 2);
    QVERIFY(insert.size() < QueueSnapshotWorker::kMinPacketBytes);

    // The small edit follows the large queue to the worker and applies
    // after it, so it fits the rows.
    client.submitWorkerSnapshot(full);
    QVERIFY(client.workerSnapshotsPending());
    client.submitWorkerSnapshot(insert);
    QTRY_VERIFY(!client.workerSnapshotsPending());
    QTRY_COMPARE(client.queueLength(), kRows + 2);
    QCOMPARE(client.m_queueRevision, quint64(2));
    QVERIFY(!client.m_queueResyncRequested);
    QCOMPARE(model->rowAt(0)->title, QStringLiteral("inserted 0"));
    QCOMPARE(model->rowAt(2)->title, QStringLiteral("1:0"));
    QCOMPARE(model->rowAt(kRows + 1)->title, QStringLiteral("1:%1").arg(kRows - 1));
    QTRY_VERIFY(snapshotChanged.count() > 0);

    // A large packet that does not decode is reported, as it is when it
    // decodes here.
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    QByteArray broken = fullQueuePacket(3, kRows);
    broken.chop(1);
    client.submitWorkerSnapshot(broken);
    QTRY_COMPARE(errors.count(), 1);
    QVERIFY(errors.at(0).at(0).toString().contains(QStringLiteral("invalid bridge packet")));
    QCOMPARE(client.m_queueRevision, quint64(2));

    // A packet of an earlier generation is not applied.
    client.submitWorkerSnapshot(fullQueuePacket(3, kRows));
    client.m_snapshotWorker->invalidate();
    QVERIFY(!client.workerSnapshotsPending());
    QTest::qWait(100);
    QCoreApplication::processEvents();
    QCOMPARE(client.m_queueRevision, quint64(2));
    QCOMPARE(client.queueLength(), kRows + 2);
}

void BridgeClientTest::libraryTreesWaitForTheWorkerSnapshotsBeforeThem() {
    BridgeClient client;
    isolateBridgeClient(client);
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QStringList order;
    connect(model, &QAbstractItemModel::modelReset, &client, [&]() {
        order.push_back(QStringLiteral("queue %1").arg(model->rowCount()));
    });
    connect(&client, &BridgeClient::libraryTreeFrameReceived, &client, [&](int version, const QByteArray &) {
        order.push_back(QStringLiteral("tree %1").arg(version));
    });
    const auto tree = [&client](int version) {
        client.receiveLibraryTreeFrame(version, QByteArray::number(version));
    };
    // What applied once the worker's snapshots and the held tree are done.
    const auto applied = [&]() {
        if (!QTest::qWaitFor([&]() {
                return !client.workerSnapshotsPending() && !client.m_deferredTreeFrame.has_value();
            }, 10000)) {
            return QStringList{QStringLiteral("timed out")} + order;
        }
        const QStringList taken = order;
        order.clear();
        return taken;
    };
    constexpr int kRows = 6000;

    // A tree that comes between two snapshots applies between them, also
    // when both come out of the worker together.
    client.submitWorkerSnapshot(fullQueuePacket(1, kRows));
    tree(1);
    client.submitWorkerSnapshot(fullQueuePacket(2, kRows + 1));
    QCOMPARE(applied(), (QStringList{QStringLiteral("queue 6000"), QStringLiteral("tree 1"),
                                     QStringLiteral("queue 6001")}));

    // Of many trees while snapshots decode, only the newest is kept, as the
    // bridge keeps only the newest, and it waits for every snapshot before it.
    client.submitWorkerSnapshot(fullQueuePacket(3, kRows));
    for (int version = 2; version <= 50; ++version) {
        tree(version);
        QVERIFY(client.m_deferredTreeFrame.has_value());
        QCOMPARE(client.m_deferredTreeFrame->version, version);
    }
    client.submitWorkerSnapshot(fullQueuePacket(4, kRows + 1));
    tree(51);
    tree(52);
    QCOMPARE(client.m_deferredTreeFrame->version, 52);
    QCOMPARE(client.m_deferredTreeFrame->afterSnapshot, client.m_lastWorkerSnapshot);
    QCOMPARE(applied(), (QStringList{QStringLiteral("queue 6000"), QStringLiteral("queue 6001"),
                                     QStringLiteral("tree 52")}));
    QCOMPARE(client.libraryVersion(), 52);

    // A tree held when a generation is dropped applies once nothing is
    // pending.
    client.submitWorkerSnapshot(fullQueuePacket(5, kRows));
    tree(53);
    client.m_snapshotWorker->invalidate();
    client.applyWorkerSnapshots();
    QVERIFY(!client.m_deferredTreeFrame.has_value());
    QCOMPARE(client.libraryVersion(), 53);
    order.clear();

    // After a dropped generation, trees still go between the snapshots
    // around them.
    client.submitWorkerSnapshot(fullQueuePacket(6, kRows));
    client.m_snapshotWorker->invalidate();
    client.submitWorkerSnapshot(fullQueuePacket(7, kRows + 1));
    tree(54);
    client.submitWorkerSnapshot(fullQueuePacket(8, kRows));
    QCOMPARE(applied(), (QStringList{QStringLiteral("queue 6001"), QStringLiteral("tree 54"),
                                     QStringLiteral("queue 6000")}));
}

void BridgeClientTest::libraryTreesBehindWorkerSnapshotsDoNotSpinTheWakeUp() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QVERIFY(bridge.m_bridgeWakeNotifier != nullptr);
    // A worker whose results wait until the test applies them, which keeps
    // its snapshot pending while the bridge runs.
    bridge.m_snapshotWorker->stop();
    bridge.m_snapshotWorker = std::make_unique<QueueSnapshotWorker>([]() {});
    bridge.m_queueRowsModel.setRowReleaser([worker = bridge.m_snapshotWorker.get()](QVector<QueueRowData> &&rows) {
        worker->release(std::move(rows));
    });
    QTest::qWait(300);

    auto *model = qobject_cast<QueueRowsModel *>(bridge.queueRows());
    QStringList order;
    connect(model, &QAbstractItemModel::modelReset, &bridge, [&]() { order.push_back(QStringLiteral("queue")); });
    connect(&bridge, &BridgeClient::libraryTreeFrameReceived, &bridge,
            [&](int, const QByteArray &) { order.push_back(QStringLiteral("tree")); });
    int wakeUps = 0;
    connect(bridge.m_bridgeWakeNotifier, &QSocketNotifier::activated, &bridge, [&]() { ++wakeUps; });

    bridge.submitWorkerSnapshot(fullQueuePacket(1, 6000));
    QVERIFY(bridge.workerSnapshotsPending());
    // A new library folder makes the bridge send a library tree.
    bridge.addLibraryRoot(root.path(), QString());
    // Until the tree is taken, the bridge wakes the client again each time
    // round the event loop.
    QTRY_VERIFY_WITH_TIMEOUT(bridge.m_deferredTreeFrame.has_value() || wakeUps > 1000, 15000);
    QVERIFY2(bridge.m_deferredTreeFrame.has_value(),
             qPrintable(QStringLiteral("%1 wake-ups and no tree taken").arg(wakeUps)));
    // Taken, it wakes the client only for new traffic: a few times.
    const int wakeUpsBefore = wakeUps;
    QTest::qWait(300);
    QVERIFY2(wakeUps - wakeUpsBefore < 30, qPrintable(QString::number(wakeUps - wakeUpsBefore)));
    QVERIFY2(wakeUps < 100, qPrintable(QString::number(wakeUps)));
    QVERIFY(order.isEmpty());
    QVERIFY(bridge.workerSnapshotsPending());

    // Once the snapshot applies, the tree follows it.
    QTRY_VERIFY((bridge.applyWorkerSnapshots(), !bridge.workerSnapshotsPending()));
    QVERIFY(!bridge.m_deferredTreeFrame.has_value());
    QVERIFY(order.size() >= 2);
    QCOMPARE(order.first(), QStringLiteral("queue"));
    QVERIFY(order.contains(QStringLiteral("tree")));
}

void BridgeClientTest::gaplessAndRepeatOneMoveOnlyThePlayingRow() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QStringList paths = numberedPaths(3);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, paths)));
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(paths.at(0), 1.0, 1)));
    auto *model = qobject_cast<QueueRowsModel *>(client.queueRows());
    QueueRowSignals rowSignals(model);

    // A gapless handoff and a Repeat-One restart carry only the playback
    // section: the playing row moves, and no queue row changes.
    auto gapless = playbackSnapshot(paths.at(1), 0.0, 2);
    gapless.playback.currentQueueIndex = 1;
    client.m_pollTrackIdentityChanged = false;
    QVERIFY(client.processBinarySnapshot(gapless));
    QCOMPARE(client.playingQueueIndex(), 1);
    QVERIFY(client.m_pollTrackIdentityChanged);

    auto repeatOne = playbackSnapshot(paths.at(1), 0.0, 3);
    repeatOne.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(repeatOne));
    QCOMPARE(client.playingQueueIndex(), 1);
    QCOMPARE(client.m_currentTrackToken, quint64(3));
    QCOMPARE(client.currentTrackPath(), paths.at(1));

    // An edit before the playing row arrives with the new playing index.
    auto edit = queueDeltaSnapshot(1, 2, 2, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)});
    edit.playback = repeatOne.playback;
    edit.playback.currentQueueIndex = 0;
    QVERIFY(client.processBinarySnapshot(edit));
    QCOMPARE(client.playingQueueIndex(), 0);
    QCOMPARE(client.queuePathAt(0), paths.at(1));
    QCOMPARE(rowSignals.resets.count(), 0);
    QCOMPARE(rowSignals.updates.count(), 0);
    QCOMPARE(rowSignals.removes.count(), 1);
}

// A queue edit can reach the client with the playing index from before it,
// which then names another row: the current track's own row is marked
// playing and gives the transport its length.
void BridgeClientTest::aPlayingIndexFromBeforeAnEditMarksOnlyTheCurrentTracksRow() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QStringList paths = numberedPaths(3);
    auto queue = fullQueueSnapshot(1, paths);
    queue.queue.tracks[0].lengthSeconds = 61.0f;
    queue.queue.tracks[1].lengthSeconds = 62.0f;
    queue.queue.tracks[2].lengthSeconds = 63.0f;
    QVERIFY(client.processBinarySnapshot(queue));
    auto playing = playbackSnapshot(paths.at(1), 1.0, 1);
    playing.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(playing));
    QCOMPARE(client.playingQueueIndex(), 1);
    QCOMPARE(client.playingQueueLengthText(), QStringLiteral("1:02"));

    // Row 0 goes, and the index still says row 1, which is the last
    // track's now.
    auto edit = queueDeltaSnapshot(1, 2, 2, {queueOp(BinaryBridgeCodec::QueueOpRemove, 0, 1)});
    edit.playback = playing.playback;
    QVERIFY(client.processBinarySnapshot(edit));
    QCOMPARE(client.queuePathAt(0), paths.at(1));
    QCOMPARE(client.playingQueueIndex(), 0);
    QCOMPARE(client.playingQueueLengthText(), QStringLiteral("1:02"));

    // A new queue without the track marks no row and gives no length.
    auto replaced = fullQueueSnapshot(3, {paths.at(2), paths.at(0)});
    replaced.playback = playing.playback;
    QVERIFY(client.processBinarySnapshot(replaced));
    QCOMPARE(client.playingQueueIndex(), -1);
    QCOMPARE(client.playingQueueLengthText(), QString());
}

// The current track's length from its queue row, which stays while it is
// stopped, follows the row as its tags are read and the track as it
// changes, gapless and Repeat One too, and goes with the queue.
void BridgeClientTest::playingQueueLengthFollowsTheCurrentRow() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QStringList paths = numberedPaths(2);
    auto queue = fullQueueSnapshot(1, paths);
    queue.queue.tracks[0].lengthSeconds = 245.0f;
    queue.queue.tracks[1].lengthSeconds = -1.0f;
    QVERIFY(client.processBinarySnapshot(queue));
    QCOMPARE(client.playingQueueLengthText(), QString());

    auto stopped = playbackSnapshot(paths.at(0), 0.0, 1);
    stopped.playback.state = 0;
    stopped.playback.durationSeconds = 0.0;
    stopped.playback.currentQueueIndex = -1;
    client.m_pollSnapshotChanged = false;
    QVERIFY(client.processBinarySnapshot(stopped));
    QCOMPARE(client.playingQueueLengthText(), QStringLiteral("4:05"));
    // The poll that took it tells the views.
    QVERIFY(client.m_pollSnapshotChanged);

    auto gapless = playbackSnapshot(paths.at(1), 0.0, 2);
    gapless.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(gapless));
    QCOMPARE(client.playingQueueLengthText(), formatQueueDuration(-1.0));
    // The row's tags are read.
    auto read = fullQueueSnapshot(2, paths);
    read.queue.tracks[0].lengthSeconds = 245.0f;
    read.queue.tracks[1].lengthSeconds = 62.0f;
    read.playback = gapless.playback;
    QVERIFY(client.processBinarySnapshot(read));
    QCOMPARE(client.playingQueueLengthText(), QStringLiteral("1:02"));
    auto repeatOne = playbackSnapshot(paths.at(1), 0.0, 3);
    repeatOne.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(repeatOne));
    QCOMPARE(client.playingQueueLengthText(), QStringLiteral("1:02"));

    auto cleared = fullQueueSnapshot(3, {});
    cleared.playback.present = true;
    cleared.playback.state = 0;
    cleared.playback.currentQueueIndex = -1;
    QVERIFY(client.processBinarySnapshot(cleared));
    QCOMPARE(client.playingQueueLengthText(), QString());
}

void BridgeClientTest::realBridgeQueueEditsArriveAsRowSignals() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const QString &name : {QStringLiteral("a.flac"), QStringLiteral("b.flac"),
             QStringLiteral("c.flac")}) {
        QFile file(base + QLatin1Char('/') + name);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(file.fileName());
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    bridge.clearQueue();
    bridge.appendPaths(paths);
    // The append may arrive whole, merged with the cleared queue the
    // client had not taken yet.
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 3, 10000);
    QCOMPARE(queuePaths(bridge), paths);
    auto *model = qobject_cast<QueueRowsModel *>(bridge.queueRows());
    QueueRowSignals rowSignals(model);

    bridge.removeAt(1);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 2, 10000);
    bridge.moveQueue(1, 0);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queuePathAt(0), paths.at(2), 10000);
    QCOMPARE(queuePaths(bridge), (QStringList{paths.at(2), paths.at(0)}));

    // The edits arrived as row signals.
    QCOMPARE(rowSignals.resets.count(), 0);
    QCOMPARE(rowSignals.removes.count(), 1);
    QCOMPARE(rowSignals.moves.count(), 1);
    QVERIFY(!bridge.m_queueResyncRequested);

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::aSelectionFollowsAQueueChangeMadeBeforeItsEcho() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac", "d.flac"}) {
        QFile file(base + QLatin1Char('/') + QLatin1String(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(file.fileName());
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    bridge.clearQueue();
    bridge.appendPaths(paths);
    QTRY_VERIFY_WITH_TIMEOUT(queuePaths(bridge) == paths, 10000);
    QCOMPARE(bridge.playbackState(), QStringLiteral("Stopped"));

    // The move is made before the selection's echo can arrive. Nothing plays,
    // so no snapshot comes after the one that reports where the row went.
    bridge.selectQueueIndex(1);
    bridge.moveQueue(1, 3);
    QCOMPARE(bridge.selectedQueueIndex(), 1);
    const QStringList moved{paths.at(0), paths.at(2), paths.at(3), paths.at(1)};
    QTRY_VERIFY_WITH_TIMEOUT(queuePaths(bridge) == moved, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 3, 2000);

    // A removal before the selected row moves it the same way.
    bridge.selectQueueIndex(2);
    bridge.removeAt(0);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 3, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 1, 2000);

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::aRestoredRowSelectedOnUndoStaysSelected() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const char *name : {"a.flac", "b.flac", "c.flac", "d.flac"}) {
        QFile file(base + QLatin1Char('/') + QLatin1String(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(file.fileName());
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    bridge.clearQueue();
    bridge.appendPaths(paths);
    QTRY_VERIFY_WITH_TIMEOUT(queuePaths(bridge) == paths, 10000);
    bridge.selectQueueIndex(2);
    bridge.removeIndices({QVariant(0), QVariant(1)});
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queueLength() == 2 && bridge.queueUndoId() > 0, 10000);
    QCOMPARE(bridge.selectedQueueIndex(), 0);

    // The queue controller selects a restored row the moment it is told of
    // them, in the turn that took the backend's selection.
    QObject context;
    connect(&bridge, &BridgeClient::queueUndoRestored, &context,
        [&bridge](const QVariantList &rows) { bridge.selectQueueIndex(rows.first().toInt()); });
    bridge.undoQueueChange();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 4, 10000);
    QCOMPARE(bridge.selectedQueueIndex(), 0);

    // The backend has that row selected too: it follows the row it moves.
    bridge.moveQueue(0, 3);
    QTRY_VERIFY_WITH_TIMEOUT(bridge.queuePathAt(3) == paths.at(0), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.selectedQueueIndex(), 3, 2000);

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::aSelectionStandsUntilItsEcho() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(5), 0)));

    client.selectQueueIndex(2);
    QCOMPARE(client.selectedQueueIndex(), 2);
    // A section the backend sent before it read the selection, such as an
    // edit from MPRIS or a tag refresh, does not take it back.
    client.processBinarySnapshot(queueDeltaSnapshot(1, 2, 5, {}, 0, 0));
    QCOMPARE(client.selectedQueueIndex(), 2);
    // Nor does playback moving on, which carries no queue.
    QVERIFY(client.processBinarySnapshot(
        playbackSnapshot(QStringLiteral("/music/1.flac"), 1.0, 1)));
    QCOMPARE(client.selectedQueueIndex(), 2);

    // Arrow keys: each row's echo is older than the next row.
    client.selectQueueIndex(3);
    client.selectQueueIndex(4);
    QCOMPARE(client.m_queueSelectionsSent, quint64(3));
    client.processBinarySnapshot(queueDeltaSnapshot(2, 2, 5, {}, 2, 1));
    QCOMPARE(client.selectedQueueIndex(), 4);
    client.processBinarySnapshot(queueDeltaSnapshot(2, 2, 5, {}, 3, 2));
    QCOMPARE(client.selectedQueueIndex(), 4);

    // The echo of the last says where the backend has it, at once.
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(
        2, 3, 5, {queueOp(BinaryBridgeCodec::QueueOpMove, 4, 1)}, 1, 3)));
    QCOMPARE(client.selectedQueueIndex(), 1);

    // After it, the backend's selection counts from the first section on.
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(
        3, 4, 5, {queueOp(BinaryBridgeCodec::QueueOpMove, 1, 0)}, 0, 3)));
    QCOMPARE(client.selectedQueueIndex(), 0);
}

void BridgeClientTest::aSelectionStandsOverASectionTheRowsCannotTake() {
    BridgeClient client;
    isolateBridgeClient(client);
    int commands = 0;
    client.m_sendCommandOverride = [&commands](const QByteArray &) {
        ++commands;
        return true;
    };
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(5), 0)));
    client.selectQueueIndex(2);
    QCOMPARE(commands, 1);

    // The section echoes the selection, but builds on rows the client does
    // not have; its header is not the selection of the rows here.
    client.processBinarySnapshot(queueDeltaSnapshot(9, 10, 2, {}, 1, 1));
    QCOMPARE(client.selectedQueueIndex(), 2);
    QCOMPARE(commands, 2);

    // The whole queue the client asked for settles it.
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(10, numberedPaths(2), 1, 1)));
    QCOMPARE(client.selectedQueueIndex(), 1);
}

void BridgeClientTest::aSelectionTheBackendNeverGotHoldsNothing() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_sendCommandOverride = [](const QByteArray &) { return false; };
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(5), 0)));

    client.selectQueueIndex(2);
    QCOMPARE(client.m_queueSelectionsSent, quint64(0));
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(1, 2, 5, {}, 0, 0)));
    QCOMPARE(client.selectedQueueIndex(), 0);
}

void BridgeClientTest::playingARowHoldsNoSelection() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    QVERIFY(client.processBinarySnapshot(fullQueueSnapshot(1, numberedPaths(5), 0)));

    client.playAt(3);
    QCOMPARE(client.selectedQueueIndex(), 0);
    // The backend selects the row it plays, and a move after it counts.
    QVERIFY(client.processBinarySnapshot(queueDeltaSnapshot(
        1, 2, 5, {queueOp(BinaryBridgeCodec::QueueOpMove, 3, 4)}, 4, 0)));
    QCOMPARE(client.selectedQueueIndex(), 4);
}

void BridgeClientTest::selectionSerialIsDecodedAndSentAsTheBackendReadsIt() {
    QByteArray section;
    putQueueHeader(section, BinaryBridgeCodec::QueueDelta, 2, 0, 0x0102030405060708ULL);
    putLe<quint64>(section, 2);
    putLe<quint32>(section, 0);
    QCOMPARE(qFromLittleEndian<quint64>(section.constData() + 17), 0x0102030405060708ULL);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(queuePacket(section), &decoded, &error),
        qPrintable(error));
    QCOMPARE(decoded.queue.selectionSerial, quint64(0x0102030405060708ULL));
    QCOMPARE(decoded.queue.selectedIndex, -1);
    QVERIFY(decoded.queue.ops.isEmpty());

    const QByteArray command = BinaryBridgeCodec::encodeCommandSelectQueue(7, 9, 2);
    QCOMPARE(qFromLittleEndian<quint16>(command.constData()),
        quint16(BinaryBridgeCodec::CmdSelectQueue));
    QCOMPARE(command.size(), 6 + 20);
}

void BridgeClientTest::inProcessBridgeInstallsWakeNotifier() {
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QVERIFY(client.m_bridgeWakeFd >= 0);
    QVERIFY(client.m_bridgeWakeNotifier != nullptr);
    QVERIFY(client.m_bridgeWakeNotifier->isEnabled());

    isolateBridgeClient(client);
}

void BridgeClientTest::aStalledClientReceivesTheLatestQueueAndEveryError() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    QStringList paths;
    for (const QString &name : {QStringLiteral("a.flac"), QStringLiteral("b.flac")}) {
        QFile file(base + QLatin1Char('/') + name);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
        paths.push_back(file.fileName());
    }
    BridgeClient bridge;
    QVERIFY(bridge.m_ffiBridge != nullptr);
    QVERIFY(bridge.m_bridgeWakeNotifier != nullptr);
    const int wakeFd = bridge.m_bridgeWakeFd;
    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    // The client has taken everything, so the next event published wakes it.
    QTRY_VERIFY_WITH_TIMEOUT(
        !wakeFdIsReadable(wakeFd) && bridge.m_bridgeWakeNotifier->isEnabled()
            && !bridge.m_bridgePollTimer.isActive(),
        10000);
    QSignalSpy errors(&bridge, &BridgeClient::bridgeError);

    // The UI thread stalls: the event loop does not run, so nothing drains
    // the bridge. The queue changes, and the bridge sends it once: with
    // nothing playing, its snapshot is the first event published, and the
    // wake fd says when it waits for the client.
    bridge.m_bridgePollTimer.stop();
    bridge.m_bridgeWakeNotifier->setEnabled(false);
    bridge.appendPaths(paths);
    QVERIFY(wakeFdIsReadable(wakeFd, 10000));
    // Far more events than the bridge used to keep follow the queue.
    constexpr int kErrors = 30;
    for (int i = 0; i < kErrors; ++i) {
        QVERIFY(!sendUnknownCommand(bridge.m_ffiBridge));
    }

    bridge.m_bridgeWakeNotifier->setEnabled(true);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 2, 10000);
    QCOMPARE(bridge.queuePathAt(0), paths.at(0));
    QCOMPARE(bridge.queuePathAt(1), paths.at(1));
    QTRY_COMPARE_WITH_TIMEOUT(unknownCommandErrors(errors), kErrors, 10000);

    bridge.clearQueue();
    QTRY_COMPARE_WITH_TIMEOUT(bridge.queueLength(), 0, 10000);
    isolateBridgeClient(bridge);
}

void BridgeClientTest::aDrainEndsWithNoWakeupPending() {
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QVERIFY(client.m_bridgeWakeNotifier != nullptr);
    const int wakeFd = client.m_bridgeWakeFd;

    // Stop the backend, so only this test queues events from here on.
    const QByteArray shutdown =
        BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdShutdown);
    QVERIFY(ferrous_ffi_bridge_send_binary(
        client.m_ffiBridge,
        reinterpret_cast<const std::uint8_t *>(shutdown.constData()),
        static_cast<std::size_t>(shutdown.size())));
    QTRY_VERIFY_WITH_TIMEOUT(!client.backendFailure().isEmpty(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        !wakeFdIsReadable(wakeFd) && client.m_bridgeWakeNotifier->isEnabled()
            && !client.m_bridgePollTimer.isActive(),
        10000);

    QSignalSpy wakeups(client.m_bridgeWakeNotifier, &QSocketNotifier::activated);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    QVERIFY(!sendUnknownCommand(client.m_ffiBridge));
    QVERIFY(wakeFdIsReadable(wakeFd));
    QTRY_COMPARE(unknownCommandErrors(errors), 1);
    // The poll acknowledged after draining, so nothing is left to wake for.
    QVERIFY(!wakeFdIsReadable(wakeFd));
    QTest::qWait(100);
    QCOMPARE(wakeups.count(), 1);
    QVERIFY(client.m_bridgeWakeNotifier->isEnabled());
}

void BridgeClientTest::scheduleBridgePollDisablesWakeNotifierAndPrefersSoonerRearm() {
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QVERIFY(client.m_bridgeWakeNotifier != nullptr);

    client.m_bridgePollTimer.stop();
    client.m_bridgeWakeNotifier->setEnabled(true);
    client.scheduleBridgePoll(160);
    QVERIFY(client.m_bridgePollTimer.isActive());
    QCOMPARE(client.m_bridgePollTimer.interval(), 160);
    QVERIFY(!client.m_bridgeWakeNotifier->isEnabled());

    client.scheduleBridgePoll(0);
    QCOMPARE(client.m_bridgePollTimer.interval(), 0);
    QVERIFY(!client.m_bridgeWakeNotifier->isEnabled());

    isolateBridgeClient(client);
}

void BridgeClientTest::bridgePollRunResultCountsPrecomputedSpectrogramWork() {
    BridgeClient::BridgePollRunResult result;
    result.processedPrecomputedFrames = 1;
    result.processedPrecomputedBytes = 4096;
    result.precomputedPopMs = 2.0;
    result.precomputedDispatchMs = 3.0;
    result.maxPrecomputedFrameMs = 3.0;

    QVERIFY(result.anyWorkProcessed());
    QVERIFY(!result.shouldContinueImmediately());
    QCOMPARE(result.precomputedPopMs, 2.0);
    QCOMPARE(result.precomputedDispatchMs, 3.0);
    QCOMPARE(result.maxPrecomputedFrameMs, 3.0);

    result.precomputedCapSaturated = true;
    QVERIFY(result.shouldContinueImmediately());
}

void BridgeClientTest::precomputedSpectrogramChunksRouteDirectlyToRegisteredItems() {
    BridgeClient client;
    isolateBridgeClient(client);

    SpectrogramItem left;
    SpectrogramItem right;
    left.setWidth(320);
    right.setWidth(320);

    client.registerSpectrogramItem(&left, 0);
    client.registerSpectrogramItem(&right, 1);

    QSignalSpy legacyPayloadSpy(&client, &BridgeClient::precomputedSpectrogramChunkReady);
    QSignalSpy channelLayoutSpy(&client, &BridgeClient::precomputedSpectrogramChannelsReady);

    const QByteArray raw = makePrecomputedFrame(4, 2, 3, 0, 12, 42, 7);
    const BridgeClient::PrecomputedDispatchStats stats =
        client.parsePrecomputedSpectrogramFrame(raw);

    QVERIFY(stats.valid);
    QCOMPARE(channelLayoutSpy.count(), 1);
    QCOMPARE(channelLayoutSpy.takeFirst().at(0).toInt(), 2);
    QCOMPARE(legacyPayloadSpy.count(), 0);

    QVERIFY(left.m_precomputedReady);
    QVERIFY(right.m_precomputedReady);
    QCOMPARE(left.m_ringCapacity > 0, true);
    QCOMPARE(right.m_ringCapacity > 0, true);
    QCOMPARE(left.m_ring.column(0)[0], static_cast<quint8>(0x11));
    QCOMPARE(right.m_ring.column(0)[0], static_cast<quint8>(0x77));
}

void BridgeClientTest::spectrogramFramesCarryHopsOfMoreThanSixteenBits() {
    // 384 kHz zoomed out all the way: columns 163,840 samples apart.
    BridgeClient client;
    isolateBridgeClient(client);
    SpectrogramItem pane;
    pane.setWidth(1920);
    client.registerSpectrogramItem(&pane, 0);
    const QByteArray frame =
        makePrecomputedFrame(4, 1, 3, 0, 20'000, 42, 1, 1920, 163'840, 384'000);
    const BridgeClient::PrecomputedDispatchStats stats =
        client.parsePrecomputedSpectrogramFrame(frame);
    QVERIFY(stats.valid);
    QCOMPARE(stats.sampleRate, 384000);
    QCOMPARE(stats.hopSize, 163840);
    QCOMPARE(stats.widgetWidth, 1920);
    QCOMPARE(pane.m_precomputedHopSize, 163840);
    QCOMPARE(pane.m_precomputedSampleRateHz, 384000);
}

void BridgeClientTest::spectrogramFramesCarryTheTracksFrames() {
    // Each frame carries the frames of the file its columns are of, which
    // a pane reckons the end of a session at another zoom by, and the end
    // of its own session, which its centered view ends at (issue 436);
    // the Rust side's layout is tested in
    // precomputed_spectrogram_frame_includes_generation. A long track at
    // 384 kHz has more than 32 bits of them.
    BridgeClient client;
    isolateBridgeClient(client);
    SpectrogramItem pane;
    pane.setWidth(1920);
    pane.setDisplayMode(1);
    client.registerSpectrogramItem(&pane, 0);
    constexpr quint64 frames = 5'000'000'000ULL;
    const QByteArray frame = makePrecomputedFrame(
        4, 1, 3, 0, 20'000, 42, 1, 1920, 1'024, 48'000, 2'048, frames, 19'500);
    const BridgeClient::PrecomputedDispatchStats stats =
        client.parsePrecomputedSpectrogramFrame(frame);
    QVERIFY(stats.valid);
    QCOMPARE(stats.trackFrames, frames);
    // And where the session's centered view ends.
    QCOMPARE(stats.endColumn, 19'500);
    QCOMPARE(pane.m_precomputedEndColumn, 19'500);
    QCOMPARE(stats.fftSize, 2048);
    QCOMPARE(pane.m_precomputedTrackFrames, frames);
    QCOMPARE(pane.m_precomputedFftSize, 2048);
    QCOMPARE(pane.m_ring.column(0)[0], static_cast<quint8>(0x11));

    // A session that does not know it, such as one that went on from an
    // earlier file, says so.
    const QByteArray unknown =
        makePrecomputedFrame(4, 1, 3, 3, 20'000, 42, 1, 1920, 1'024, 48'000, 2'048, 0);
    QVERIFY(client.parsePrecomputedSpectrogramFrame(unknown).valid);
    QCOMPARE(pane.m_precomputedTrackFrames, quint64(0));
    QCOMPARE(pane.m_precomputedEndColumn, 0);
}

void BridgeClientTest::spectrogramResetFramesSayHowTheirColumnsArePlaced() {
    // A reset says whether its session's columns go where their column
    // puts them, as the worker's view was centered when it made it; a
    // rolling pane takes them so (#625). The Rust side's layout is tested in
    // precomputed_spectrogram_frame_includes_generation.
    for (const bool placedByColumn : {false, true}) {
        BridgeClient client;
        isolateBridgeClient(client);
        SpectrogramItem pane;
        pane.setWidth(1920);
        pane.setDisplayMode(0);
        client.registerSpectrogramItem(&pane, 0);
        const QByteArray frame = makePrecomputedFrame(
            4, 1, 3, 500, 20'000, 42, 1, 1920, 1'024, 48'000, 2'048, 0, 0, placedByColumn);
        const BridgeClient::PrecomputedDispatchStats stats =
            client.parsePrecomputedSpectrogramFrame(frame);
        QVERIFY(stats.valid);
        QCOMPARE(stats.placedByColumn, placedByColumn);
        QCOMPARE(stats.dataBytes, qsizetype{12});
        QCOMPARE(pane.m_ringColumnBase.has_value(), placedByColumn);
        if (placedByColumn) {
            // Counted from the session's first column, numbered a capacity
            // on for the history a rolling view takes left of it.
            QCOMPARE(*pane.m_ringColumnBase + pane.m_ringCapacity, qint64{500});
        }
        QCOMPARE(pane.m_ring.column(0)[0], static_cast<quint8>(0x11));
    }
}

void BridgeClientTest::spectrogramHandOverFramesGiveTheColumnsToTheNewPlay() {
    // The same file played again: a frame with no columns hands those of
    // its plays from the frame's replaced token on over to the new play's
    // token, which the refill that follows keeps; the Rust side's layout is
    // tested in precomputed_spectrogram_frame_includes_generation. Also
    // where the view never had the play between, whose refill a later one
    // superseded. A frame whose plays the view holds none of changes
    // nothing.
    BridgeClient client;
    isolateBridgeClient(client);
    SpectrogramItem pane;
    pane.setWidth(1920);
    pane.setDisplayMode(1);
    client.registerSpectrogramItem(&pane, 0);
    QVERIFY(client.parsePrecomputedSpectrogramFrame(makePrecomputedFrame(
        4, 1, 3, 0, 20'000, 42, 1, 1920, 1'024, 48'000, 2'048, 0, 0, true)).valid);
    QCOMPARE(pane.m_precomputedTrackToken, quint64{42});

    const QByteArray otherTrack = makePrecomputedFrame(
        0, 1, 0, 0, 0, 44, 2, 0, 0, 0, 0, 0, 0, false, false, 43);
    QCOMPARE(client.parsePrecomputedSpectrogramFrame(otherTrack).replacesToken, quint64{43});
    QCOMPARE(pane.m_precomputedTrackToken, quint64{42});

    // Play 44 of the file played as 41 and 42 (and 43, whose refill never
    // came).
    const QByteArray handOver = makePrecomputedFrame(
        0, 1, 0, 0, 0, 44, 2, 0, 0, 0, 0, 0, 0, false, false, 41);
    const BridgeClient::PrecomputedDispatchStats stats =
        client.parsePrecomputedSpectrogramFrame(handOver);
    QVERIFY(stats.valid);
    QCOMPARE(stats.replacesToken, quint64{41});
    QCOMPARE(stats.trackToken, quint64{44});
    QCOMPARE(pane.m_precomputedTrackToken, quint64{44});
    QCOMPARE(pane.m_ringColumnToken, quint64{44});
    QVERIFY(pane.m_trackColumnToSeqByToken.contains(44));
    QVERIFY(!pane.m_trackColumnToSeqByToken.contains(42));
    for (int slot = 0; slot < 3; ++slot) {
        QCOMPARE(pane.m_ringTrackToken[static_cast<size_t>(slot)], quint64{44});
    }
    QCOMPARE(pane.m_ring.column(0)[0], static_cast<quint8>(0x11));
}

void BridgeClientTest::cappedSpectrogramFramesShrinkEachPanesRingColumns() {
    // A 5.1 track's six per-channel panes. With the frequency cap a frame
    // carries only the bins up to the cap, and its FFT size, which the
    // panes' bands follow; each pane's ring holds a column in that many
    // bytes. At FFT 2048: 1,025 bins at Nyquist, 513 up to 24 kHz of a
    // 96 kHz track, 257 of a 192 kHz one.
    for (int mode : {0, 1}) {
        BridgeClient client;
        isolateBridgeClient(client);
        std::array<SpectrogramItem, 6> panes;
        for (int channel = 0; channel < 6; ++channel) {
            panes[static_cast<size_t>(channel)].setWidth(1920);
            panes[static_cast<size_t>(channel)].setDisplayMode(mode);
            client.registerSpectrogramItem(&panes[static_cast<size_t>(channel)], channel);
        }
        quint64 generation = 0;
        // (rate, bins, top of the band)
        for (const auto &[rate, bins, topHz] : {
                 std::tuple{96000, 1025, 48000.0},
                 std::tuple{96000, 513, 24000.0},
                 std::tuple{192000, 257, 24000.0},
                 std::tuple{192000, 1025, 96000.0}}) {
            ++generation;
            const auto hop = ferrous_ffi_spectrogram_reference_hop(static_cast<std::uint32_t>(rate));
            QByteArray frame = makePrecomputedFrame(
                bins, 6, 3, 0, 20'000, 42, generation, 1920, hop,
                static_cast<quint32>(rate), 2048);
            frame[47] = 1;
            frame[48] = 1;
            const BridgeClient::PrecomputedDispatchStats stats =
                client.parsePrecomputedSpectrogramFrame(frame);
            QVERIFY(stats.valid);
            QCOMPARE(stats.fftSize, 2048);
            QCOMPARE(stats.dataBytes, qsizetype(3) * 6 * bins);
            const int capacity = static_cast<int>(ferrous_ffi_spectrogram_ring_capacity(
                1920, static_cast<std::uint32_t>(rate), hop,
                static_cast<std::uint32_t>(bins), 6, 1.0, mode == 1));
            for (SpectrogramItem &pane : panes) {
                QCOMPARE(pane.m_ring.bins(), bins);
                QCOMPARE(pane.m_ringCapacity, capacity);
                QCOMPARE(pane.m_ring.byteSize(), qint64(capacity) * bins);
                QCOMPARE(pane.m_ring.committedBytes(), qint64(64) * bins);
                QCOMPARE(pane.m_precomputedFftSize, 2048);
                QCOMPARE(pane.pixelToFrequencyHz(0, 100), topHz);
            }
        }
    }
}

void BridgeClientTest::spectrogramPanesSizeTheirRingsForTheWidthTheSessionDecodesFor() {
    // Each frame carries the width its session decodes for. A pane that is
    // narrower, as the main window's is right after the fullscreen viewer
    // closes, holds what that session sends; the next session, for the
    // pane, sizes the ring for the pane.
    BridgeClient client;
    isolateBridgeClient(client);
    SpectrogramItem pane;
    pane.setWidth(2545);
    pane.setDisplayMode(1);
    client.registerSpectrogramItem(&pane, 0);
    const auto capacity = [](std::uint32_t width) {
        return static_cast<int>(ferrous_ffi_spectrogram_ring_capacity(
            width, 48000, 1024, 4, 1, 1.0, true));
    };
    QVERIFY(capacity(3440) > capacity(2545));

    const auto feed = [&client](quint64 generation, int start, quint32 width, bool reset) {
        QByteArray frame = makePrecomputedFrame(4, 1, 3, start, 20'000, 42, generation, width);
        frame[47] = reset ? 1 : 0;
        frame[48] = reset ? 1 : 0;
        return client.parsePrecomputedSpectrogramFrame(frame);
    };
    const BridgeClient::PrecomputedDispatchStats viewerSession = feed(7, 0, 3440, true);
    QVERIFY(viewerSession.valid);
    QCOMPARE(viewerSession.widgetWidth, 3440);
    QCOMPARE(pane.m_ringCapacity, capacity(3440));
    // The session goes on for the viewer's width, and seeks within it.
    QVERIFY(feed(7, 3, 3440, false).valid);
    QVERIFY(feed(7, 100, 3440, true).valid);
    QCOMPARE(pane.m_ringCapacity, capacity(3440));

    QVERIFY(feed(8, 0, 2545, true).valid);
    QCOMPARE(pane.m_ringCapacity, capacity(2545));
    QCOMPARE(pane.m_ring.byteSize(), qint64(capacity(2545)) * 4);
    QCOMPARE(pane.m_ring.committedBytes(), qint64(64) * 4);
}

void BridgeClientTest::delayedSpectrogramBatchesPreserveColumnsAndRejectOldGeneration() {
    for (int mode : {0, 1}) {
        BridgeClient client;
        isolateBridgeClient(client);
        SpectrogramItem item;
        item.setWidth(320);
        item.setDisplayMode(mode);
        client.registerSpectrogramItem(&item, 0);
        for (int column = 0; column < 200; ++column) {
            auto frame = makePrecomputedFrame(4, 1, 1, column, 200, 42, 7);
            frame[47] = column == 0 ? 1 : 0;
            frame[48] = column == 0 ? 1 : 0;
            QVERIFY(client.parsePrecomputedSpectrogramFrame(frame).valid);
            if (column % 20 == 0) {
                QCoreApplication::processEvents();
                QVERIFY(client.parsePrecomputedSpectrogramFrame(
                    makePrecomputedFrame(4, 1, 3, 0, 200, 41, 6)).valid);
            }
        }
        QCOMPARE(item.m_ringWriteSeq, qint64(200));
        QCOMPARE(item.m_precomputedCommittedGeneration, quint64(7));
        for (int column = 0; column < 200; ++column) {
            QCOMPARE(item.m_ringColumnId[column], column);
            QCOMPARE(item.m_ringTrackToken[column], quint64(42));
            QCOMPARE(item.m_ring.column(column)[0], quint8(0x11));
        }
    }
}

void BridgeClientTest::spectrogramDetailedTraceLoggingRequiresExplicitOptIn() {
    qunsetenv("FERROUS_PROFILE_SPECTROGRAM_TRACE");
    SpectrogramTraceLogging::refreshDetailedSettingForTests();
    QVERIFY(!SpectrogramTraceLogging::detailedEnabled());

    qputenv("FERROUS_PROFILE_SPECTROGRAM_TRACE", "1");
    SpectrogramTraceLogging::refreshDetailedSettingForTests();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    QVERIFY(SpectrogramTraceLogging::detailedEnabled());
#else
    QVERIFY(!SpectrogramTraceLogging::detailedEnabled());
#endif

    qputenv("FERROUS_PROFILE_SPECTROGRAM_TRACE", "false");
    SpectrogramTraceLogging::refreshDetailedSettingForTests();
    QVERIFY(!SpectrogramTraceLogging::detailedEnabled());

    qunsetenv("FERROUS_PROFILE_SPECTROGRAM_TRACE");
    SpectrogramTraceLogging::refreshDetailedSettingForTests();
}

void BridgeClientTest::diagnosticsWritesBatchOffHotPath() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.filePath(QStringLiteral("diagnostics.log"));

    client.m_diagnosticsFlushTimer.stop();
    client.m_diagnosticsLogPath = logPath;
    client.m_diagnosticsQueue->m_logLines.clear();
    client.m_diagnosticsLines.clear();
    QFile::remove(logPath);

    client.logDiagnostic(QStringLiteral("ui"), QStringLiteral("first line"));
    client.logDiagnostic(QStringLiteral("ui"), QStringLiteral("second line"));

    QVERIFY(client.m_diagnosticsFlushTimer.isActive());
    QCOMPARE(client.m_diagnosticsQueue->m_logLines.size(), 2);
    QVERIFY(!QFileInfo::exists(logPath));

    QTRY_COMPARE_WITH_TIMEOUT(client.m_diagnosticsQueue->m_logLines.size(), 0, 1000);
    client.m_diagnosticsWriter->waitUntilWritten();

    QFile file(logPath);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString contents = QString::fromUtf8(file.readAll());
    QVERIFY(contents.contains(QStringLiteral("[ui] first line")));
    QVERIFY(contents.contains(QStringLiteral("[ui] second line")));
}

void BridgeClientTest::loggingDoesNotWaitForAStalledDisk() {
    // Outlive the client, whose writer waits on them.
    QSemaphore writing;
    QSemaphore diskAnswers;
    BridgeClient client;
    isolateBridgeClient(client);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.filePath(QStringLiteral("diagnostics.log"));
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    client.m_diagnosticsFlushTimer.stop();
    client.m_diagnosticsLogPath = logPath;
    client.m_diagnosticsQueue->m_logLines.clear();
    // A disk that does not answer until the test lets it.
    client.m_diagnosticsWriter = std::make_unique<DiagnosticsLog::Writer>(
        [&writing, &diskAnswers](const QString &path, const QStringList &lines) {
            writing.release();
            diskAnswers.acquire();
            return DiagnosticsLog::appendLines(path, lines);
        });

    client.logInfo(QStringLiteral("app"), QStringLiteral("line 0"));
    client.flushPendingDiagnosticDiskLines();
    QVERIFY(writing.tryAcquire(1, 5000));
    // The writer is held up in its write; logging goes on without waiting.
    QElapsedTimer elapsed;
    elapsed.start();
    MprisController controller(&client);
    for (int n = 1; n <= 200; ++n) {
        client.logInfo(QStringLiteral("app"), QStringLiteral("line %1").arg(n));
        client.flushPendingDiagnosticDiskLines();
    }
    controller.next();
    client.flushPendingDiagnosticDiskLines();
    QVERIFY2(elapsed.elapsed() < 1000, qPrintable(QString::number(elapsed.elapsed())));
    QVERIFY(!QFileInfo::exists(logPath));

    // Once the disk answers, every line is there, in order.
    diskAnswers.release(1000);
    client.m_diagnosticsWriter->waitUntilWritten();
    QFile file(logPath);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList lines =
        QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 202);
    for (int n = 0; n <= 200; ++n) {
        QVERIFY2(lines[n].endsWith(QStringLiteral("[app] info: line %1").arg(n)), qPrintable(lines[n]));
    }
    QVERIFY(lines[201].endsWith(QStringLiteral("[mpris] info: Next.")));
}

void BridgeClientTest::readingTheLogDoesNotWaitForAStalledDisk() {
    // Outlive the client, whose writer waits on them.
    QSemaphore writing;
    QSemaphore diskAnswers;
    BridgeClient client;
    isolateBridgeClient(client);
    // The read the client starts with is done.
    QTRY_VERIFY(!client.diagnosticsLoading());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    client.m_diagnosticsFlushTimer.stop();
    client.m_diagnosticsLogPath = dir.filePath(QStringLiteral("diagnostics.log"));
    client.m_diagnosticsQueue->m_logLines.clear();
    client.m_diagnosticsWriter = std::make_unique<DiagnosticsLog::Writer>(
        [&writing, &diskAnswers](const QString &path, const QStringList &lines) {
            writing.release();
            diskAnswers.acquire();
            return DiagnosticsLog::appendLines(path, lines);
        });
    client.logInfo(QStringLiteral("app"), QStringLiteral("before the reload"));
    client.flushPendingDiagnosticDiskLines();
    QVERIFY(writing.tryAcquire(1, 5000));

    // Opening Diagnostics, then Reload, while the disk does not answer.
    QElapsedTimer elapsed;
    elapsed.start();
    client.reloadDiagnosticsFromDisk();
    client.reloadDiagnosticsFromDisk();
    QVERIFY2(elapsed.elapsed() < 1000, qPrintable(QString::number(elapsed.elapsed())));
    QVERIFY(client.diagnosticsLoading());
    // The event loop goes on meanwhile.
    bool ticked = false;
    QTimer::singleShot(10, &client, [&ticked]() { ticked = true; });
    QTRY_VERIFY(ticked);
    QVERIFY(client.diagnosticsLoading());
    client.logInfo(QStringLiteral("app"), QStringLiteral("during the reload"));

    // Once the disk answers, the latest reload shows each line once.
    diskAnswers.release(1000);
    QTRY_VERIFY(!client.diagnosticsLoading());
    const QString text = client.diagnosticsText();
    QCOMPARE(text.count(QStringLiteral("[app] info: before the reload")), 1);
    QCOMPARE(text.count(QStringLiteral("[app] info: during the reload")), 1);
    QVERIFY(text.indexOf(QStringLiteral("before the reload")) < text.indexOf(QStringLiteral("during the reload")));
}

// #743: a line logged while Diagnostics is open was in neither the dialog
// nor Copy Without Paths until Reload. The dialog shows it where the reader
// is, with what they selected, and both copies have every line logged
// before the click.
void BridgeClientTest::diagnosticsShowsAndCopiesLinesLoggedWhileItIsOpen() {
    BridgeClient client;
    isolateBridgeClient(client);
    QTRY_VERIFY(!client.diagnosticsLoading());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    client.m_diagnosticsLogPath = dir.filePath(QStringLiteral("diagnostics.log"));
    for (int n = 0; n < 300; ++n) {
        client.logInfo(QStringLiteral("app"), QStringLiteral("line %1").arg(n));
    }
    // A line that the view breaks in two still counts as one of the log's.
    client.logInfo(QStringLiteral("library"), QStringLiteral("Scanning \"/fixture/a\u2028b.flac\"."));
    const auto asShown = [&client]() {
        return client.diagnosticsText().replace(QChar::LineSeparator, QLatin1Char('\n'));
    };
    // Closed, Diagnostics costs the log nothing.
    QVERIFY(!client.diagnosticsShown());
    QVERIFY(client.m_pendingDiagnosticsShownLines.isEmpty());

    static const bool registered = []() {
        FerrousLocalization::setUpApplicationDomain();
        registerFerrousQmlTypes();
        return true;
    }();
    Q_UNUSED(registered);
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components
import "dialogs" as Dialogs
ApplicationWindow {
    id: window
    required property var bridge
    width: 1000
    height: 700
    visible: true
    property alias dialog: dialog
    Components.UiPalette { id: uiPalette; windowRoot: window }
    Dialogs.DiagnosticsDialog {
        id: dialog
        uiBridge: window.bridge
        uiPalette: uiPalette
        windowRoot: window
    }
}
)QML",
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR)
                                          + QStringLiteral("/qml/DiagnosticsHarness.qml")));
    std::unique_ptr<QObject> root(
        component.createWithInitialProperties({{QStringLiteral("bridge"), QVariant::fromValue(&client)}}));
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *dialog = qobject_cast<QQuickWindow *>(root->property("dialog").value<QObject *>());
    QVERIFY(dialog != nullptr);
    auto *view = root->findChild<DiagnosticsLogView *>();
    auto *copyAll = root->findChild<QQuickItem *>(QStringLiteral("diagnosticsCopyAllButton"));
    auto *copyWithoutPaths = root->findChild<QQuickItem *>(QStringLiteral("diagnosticsCopyWithoutPathsButton"));
    QVERIFY(view != nullptr && copyAll != nullptr && copyWithoutPaths != nullptr);
    QQuickItem *flickable = view->parentItem();
    QVERIFY(flickable != nullptr && flickable->inherits("QQuickFlickable"));

    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QTRY_VERIFY(!client.diagnosticsLoading());
    QTRY_VERIFY(view->text().contains(QStringLiteral("[app] info: line 299")));

    // The reader is down the log, with some of it selected.
    QTRY_VERIFY(view->contentHeight() > view->height() + 400);
    flickable->setProperty("contentY", 300.0);
    QTRY_COMPARE(view->contentY(), 300.0);
    const int from = static_cast<int>(view->text().indexOf(QStringLiteral("line 120")));
    view->select(from, from + 200);
    const QString selected = view->selectedText();

    client.logInfo(QStringLiteral("playback"), QStringLiteral("logged while it is open"));
    QVERIFY(client.diagnosticsTextWithoutPaths().endsWith(QStringLiteral("[playback] info: logged while it is open")));
    QTRY_VERIFY(view->text().endsWith(QStringLiteral("[playback] info: logged while it is open")));
    QCOMPARE(view->contentY(), 300.0);
    QCOMPARE(view->selectionStart(), from);
    QCOMPARE(view->selectedText(), selected);
    QCOMPARE(view->text(), asShown());

    // A line logged just before a click is in its copy.
    client.logInfo(QStringLiteral("playback"), QStringLiteral("logged before Copy With Paths"));
    QGuiApplication::clipboard()->clear();
    QVERIFY(QMetaObject::invokeMethod(copyAll, "click"));
    QString copied = QGuiApplication::clipboard()->text();
    QVERIFY(copied.contains(QStringLiteral("[app] info: line 0\n")));
    QVERIFY(copied.contains(QStringLiteral("[playback] info: logged while it is open\n")));
    QVERIFY(copied.endsWith(QStringLiteral("[playback] info: logged before Copy With Paths")));
    QCOMPARE(copied.count(QStringLiteral("logged while it is open")), 1);

    client.logInfo(QStringLiteral("playback"), QStringLiteral("logged before Copy Without Paths"));
    QGuiApplication::clipboard()->clear();
    QVERIFY(QMetaObject::invokeMethod(copyWithoutPaths, "click"));
    copied = QGuiApplication::clipboard()->text();
    QVERIFY(copied.contains(QStringLiteral("[app] info: line 0\n")));
    QCOMPARE(copied.count(QStringLiteral("[playback] info: logged while it is open\n")), 1);
    QCOMPARE(copied.count(QStringLiteral("[playback] info: logged before Copy With Paths\n")), 1);
    QVERIFY(copied.endsWith(QStringLiteral("[playback] info: logged before Copy Without Paths")));
    QTRY_VERIFY(view->text().endsWith(QStringLiteral("[playback] info: logged before Copy Without Paths")));
    QCOMPARE(view->text(), asShown());

    // At its 2000 lines, the log drops its first ones, and the view each of
    // them whole, the line it breaks in two too.
    for (const int count : {1900, 200}) {
        for (int n = 0; n < count; ++n) {
            client.logInfo(QStringLiteral("app"), QStringLiteral("more %1").arg(n));
        }
        QCOMPARE(client.m_diagnosticsLines.size(), qsizetype(2000));
        QVERIFY(QMetaObject::invokeMethod(copyAll, "click"));
        QCOMPARE(view->text(), asShown());
        QCOMPARE(QGuiApplication::clipboard()->text(), asShown());
    }
    QVERIFY(!view->text().contains(QStringLiteral("b.flac")));

    QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
    QTRY_VERIFY(!dialog->isVisible());
    QVERIFY(!client.diagnosticsShown());
    QSignalSpy added(&client, &BridgeClient::diagnosticsLinesAdded);
    client.logInfo(QStringLiteral("app"), QStringLiteral("logged while it is closed"));
    QVERIFY(client.m_pendingDiagnosticsShownLines.isEmpty());
    client.flushDiagnostics();
    QCOMPARE(added.count(), 0);
    QCOMPARE(view->length(), 0);
    QVERIFY(client.diagnosticsTextWithoutPaths().endsWith(QStringLiteral("[app] info: logged while it is closed")));
}

void BridgeClientTest::reportedErrorsAreLoggedWithTheirCategoryAndSeverity() {
    BridgeClient client;
    isolateBridgeClient(client);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.filePath(QStringLiteral("diagnostics.log"));
    client.m_diagnosticsFlushTimer.stop();
    client.m_diagnosticsLogPath = logPath;
    client.m_diagnosticsQueue->m_logLines.clear();
    client.m_diagnosticsLines.clear();
    QSignalSpy errors(&client, &BridgeClient::bridgeError);

    // An error the backend sends, about a file.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.errorCategory = BinaryBridgeCodec::ErrorCategoryPlayback;
    snapshot.errorSeverity = BinaryBridgeCodec::ErrorSeverityError;
    snapshot.errorSubject = QStringLiteral("/fixture/bad.flac");
    snapshot.errorMessage = QStringLiteral("Couldn't play \u201cbad.flac\u201d; skipped it.");
    QVERIFY(!client.processBinarySnapshot(snapshot));
    // Errors from the UI, as QML reports them, the second of a category
    // the bridge does not know.
    client.reportUiError(BinaryBridgeCodec::ErrorCategoryTags,
                         BinaryBridgeCodec::ErrorSeverityWarning, QString(),
                         QStringLiteral("Saved 1 file; 1 failed.\nfirst.flac: denied"));
    client.reportUiError(99, 7, QString(), QStringLiteral("Out of range"));
    // Nothing to show is not reported.
    client.reportUiError(BinaryBridgeCodec::ErrorCategoryTags,
                         BinaryBridgeCodec::ErrorSeverityError, QString(), QStringLiteral("  "));

    // Recent Issues has each, as before.
    QCOMPARE(errors.count(), 3);
    QCOMPARE(errors[0][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryPlayback));
    QCOMPARE(errors[1][0].toString(), QStringLiteral("Saved 1 file; 1 failed.\nfirst.flac: denied"));
    QCOMPARE(errors[1][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryTags));
    QCOMPARE(errors[1][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(errors[2][1].toInt(), int(BinaryBridgeCodec::ErrorCategorySystem));
    QCOMPARE(errors[2][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityError));

    // The diagnostics log has each too, one line each, with what it is about.
    QTRY_COMPARE_WITH_TIMEOUT(client.m_diagnosticsQueue->m_logLines.size(), 0, 1000);
    client.m_diagnosticsWriter->waitUntilWritten();
    QFile file(logPath);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList lines =
        QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 3);
    QVERIFY2(lines[0].endsWith(QStringLiteral(
                 "[playback] error: Couldn't play \u201cbad.flac\u201d; skipped it. "
                 "(/fixture/bad.flac)")),
             qPrintable(lines[0]));
    QVERIFY2(lines[1].endsWith(
                 QStringLiteral("[tags] warning: Saved 1 file; 1 failed.\\nfirst.flac: denied")),
             qPrintable(lines[1]));
    QVERIFY2(lines[2].endsWith(QStringLiteral("[system] error: Out of range")),
             qPrintable(lines[2]));
    // The Diagnostics window shows them at once.
    QCOMPARE(client.m_diagnosticsLines, lines);
}

// #730: the console's lines, which ConsoleTee copies on a thread of its
// own, went to the file at once, and the app's a batch later, so the file
// and Diagnostics listed a line stamped later above earlier ones. Both
// writers' lines reach the file, the dialog and its copy in the order of
// their stamps.
void BridgeClientTest::diagnosticsKeepsTheConsoleAndTheAppInTheOrderTheyLogged() {
    // As main wires them.
    const auto queue = std::make_shared<DiagnosticsLog::LineQueue>();
    BridgeClient client(queue);
    isolateBridgeClient(client);
    QTRY_VERIFY(!client.diagnosticsLoading());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.filePath(QStringLiteral("diagnostics.log"));
    client.m_diagnosticsLogPath = logPath;
    client.m_diagnosticsLines.clear();
    // A stream of the test's own, which the tee redirects as it does stderr.
    const int console = ::open(QFile::encodeName(dir.filePath(QStringLiteral("console.txt"))).constData(),
                               O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    QVERIFY(console >= 0);
    const auto writeConsole = [console](const QByteArray &text) {
        return ::write(console, text.constData(), static_cast<size_t>(text.size())) == text.size();
    };
    const auto readLog = [&logPath]() {
        QFile file(logPath);
        return file.open(QIODevice::ReadOnly | QIODevice::Text)
            ? QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts)
            : QStringList();
    };
    QSignalSpy shown(&client, &BridgeClient::diagnosticsLinesAdded);
    client.setDiagnosticsShown(true);
    {
        ConsoleTee tee(logPath, queue);
        QVERIFY(tee.install(console, QStringLiteral("stderr")));

        client.logInfo(QStringLiteral("app"), QStringLiteral("app 0"));
        QVERIFY(writeConsole("console 0\n"));
        // Once the app has the tee's line, it logs again; the file has
        // them a batch later.
        QTRY_VERIFY(client.diagnosticsText().contains(QStringLiteral("[stderr] console 0")));
        client.logInfo(QStringLiteral("app"), QStringLiteral("app 1"));

        // And both at once, from two threads.
        std::thread writer([&writeConsole]() {
            for (int n = 1; n <= 200; ++n) {
                if (!writeConsole(QByteArrayLiteral("console ") + QByteArray::number(n) + '\n')) {
                    return;
                }
            }
        });
        for (int n = 2; n <= 200; ++n) {
            client.logInfo(QStringLiteral("app"), QStringLiteral("app %1").arg(n));
            QCoreApplication::processEvents();
        }
        writer.join();

        // A console line that the GUI thread has yet to take: the file has
        // it without it, as when it hangs, and Copy Without Paths has it.
        QVERIFY(writeConsole("logged before the copy\n"));
        const auto queued = [&queue]() {
            const std::lock_guard<std::mutex> lock(queue->m_mutex);
            return queue->m_consumerLines.join(QLatin1Char('\n')).contains(QStringLiteral("logged before the copy"));
        };
        QElapsedTimer waited;
        waited.start();
        while (!queued() && waited.elapsed() < 5000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        QVERIFY(queued());
        client.m_diagnosticsWriter->waitUntilWritten();
        QVERIFY(readLog().join(QLatin1Char('\n')).contains(QStringLiteral("[stderr] logged before the copy")));
        QGuiApplication::clipboard()->clear();
        client.copyDiagnosticsWithoutPaths();
        QVERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("[stderr] logged before the copy")));
        tee.shutdown();
    }
    ::close(console);
    client.flushDiagnostics();
    client.m_diagnosticsWriter->waitUntilWritten();

    const QRegularExpression pattern(
        QStringLiteral("^\\[([^\\]]+)\\] \\[(app|stderr)\\] (?:info: )?(app|console) (\\d+)$"));
    const auto checkOrder = [&pattern](const QStringList &lines, const char *where) {
        QDateTime previous;
        QHash<QString, int> next;
        for (const QString &line : lines) {
            const QRegularExpressionMatch match = pattern.match(line);
            if (!match.hasMatch()) {
                continue;
            }
            const QDateTime stamp = QDateTime::fromString(match.captured(1), Qt::ISODateWithMs);
            QVERIFY2(stamp.isValid(), qPrintable(line));
            QVERIFY2(!previous.isValid() || previous <= stamp,
                     qPrintable(QStringLiteral("%1: %2 after %3")
                                    .arg(QLatin1String(where), line, previous.toString(Qt::ISODateWithMs))));
            previous = stamp;
            // Each writer's own lines in their order, none lost.
            const QString source = match.captured(3);
            QCOMPARE(match.captured(4).toInt(), next.value(source));
            next[source] = match.captured(4).toInt() + 1;
        }
        QCOMPARE(next.value(QStringLiteral("app")), 201);
        QCOMPARE(next.value(QStringLiteral("console")), 201);
    };
    const QStringList logged = readLog();
    checkOrder(logged, "the file");
    // The first three as they were logged.
    const QStringList firstThree = logged.filter(pattern).mid(0, 3);
    QCOMPARE(firstThree.size(), 3);
    QVERIFY2(firstThree[0].endsWith(QStringLiteral("[app] info: app 0")), qPrintable(firstThree[0]));
    QVERIFY2(firstThree[1].endsWith(QStringLiteral("[stderr] console 0")), qPrintable(firstThree[1]));
    QVERIFY2(firstThree[2].endsWith(QStringLiteral("[app] info: app 1")), qPrintable(firstThree[2]));
    // Diagnostics shows the same lines, as they came, and copies them so.
    checkOrder(client.diagnosticsText().split(QLatin1Char('\n')), "the dialog");
    QStringList added;
    for (const QList<QVariant> &batch : std::as_const(shown)) {
        added += batch.at(0).toString().split(QLatin1Char('\n'));
    }
    checkOrder(added, "the lines added while shown");
    checkOrder(client.diagnosticsTextWithoutPaths().split(QLatin1Char('\n')), "the copy");
    client.setDiagnosticsShown(false);
}

void BridgeClientTest::profileDiagnosticsBypassUiThreadDiskQueue() {
    BridgeClient client;
    isolateBridgeClient(client);

    client.m_profileUiEnabled = true;
    client.m_diagnosticsQueue->m_logLines.clear();

    client.logProfileDiagnostic(
        QStringLiteral("ui-prof"),
        QStringLiteral("event_loop_stall ms=42 timer_ms=8 connected=1 snapshot_pending=0"));

    QCOMPARE(client.m_diagnosticsQueue->m_logLines.size(), 0);
}

void BridgeClientTest::clearDiagnosticsDropsPendingDiskWrites() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.filePath(QStringLiteral("diagnostics.log"));

    client.m_diagnosticsFlushTimer.stop();
    client.m_diagnosticsLogPath = logPath;
    client.m_diagnosticsQueue->m_logLines.clear();
    client.m_diagnosticsLines.clear();
    QFile::remove(logPath);

    client.logDiagnostic(QStringLiteral("ui"), QStringLiteral("stale line"));
    client.logDiagnostic(QStringLiteral("ui"), QStringLiteral("stale line 2"));
    QCOMPARE(client.m_diagnosticsQueue->m_logLines.size(), 2);

    client.clearDiagnostics();

    QCOMPARE(client.m_diagnosticsQueue->m_logLines.size(), 1);
    QVERIFY(client.m_diagnosticsFlushTimer.isActive());

    QTRY_COMPARE_WITH_TIMEOUT(client.m_diagnosticsQueue->m_logLines.size(), 0, 1000);
    client.m_diagnosticsWriter->waitUntilWritten();

    QFile file(logPath);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList lines =
        QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 1);
    QVERIFY(lines.first().contains(QStringLiteral("[ui] diagnostics cleared")));
}

void BridgeClientTest::scrubCommandsStayWithTheirGestureAndLeaveTheSeekSerialAlone() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> commands;
    client.m_sendCommandOverride = [&](const QByteArray &packet) {
        commands.append(packet);
        return true;
    };
    QVERIFY(!client.beginScrub(3.0, 0.5));
    auto snapshot = playbackSnapshot(QStringLiteral("/fixtures/scrub.wav"), 0.0, 7);
    snapshot.playback.state = 0;
    client.processBinarySnapshot(snapshot);
    commands.clear();
    QVERIFY(!client.beginScrub(-1.0, 0.5));
    QVERIFY(client.beginScrub(3.0, 0.5));
    client.setScrubRate(-0.2);
    client.endScrub();
    client.setScrubRate(1.0);
    client.endScrub();
    QCOMPARE(commands.size(), 3);
    using namespace BinaryBridgeCodec;
    QCOMPARE(commands.at(0), encodeScrub(CmdBeginScrub, 1, 0.5, 7, 3.0));
    QCOMPARE(commands.at(1), encodeScrub(CmdScrubRate, 1, -0.2));
    QCOMPARE(commands.at(2), encodeScrub(CmdEndScrub, 1));
    QCOMPARE(client.m_seeksSent, quint64(0));
    snapshot.playback.state = 2;
    snapshot.playback.positionAdvancing = false;
    qint64 now = monotonicNowNs();
    client.playbackClock()->setTimeSource([&now]() { return now; });
    snapshot.playback.scrubId = 1;
    snapshot.playback.scrubRate = -0.5;
    snapshot.playback.positionSampledAtNs = now;
    snapshot.playback.positionSeconds = 2.5;
    client.processBinarySnapshot(snapshot);
    QVERIFY(client.scrubbing());
    QCOMPARE(clockPosition(client), 2.5);
    now += 20'000'000;
    QCOMPARE(clockPosition(client), 2.49);
    // Delivery of the paused report can lag the last audible sample.
    // Correct the playhead without treating release as a seek.
    const auto epoch = client.playbackClock()->state().epoch;
    now += 80'000'000;
    snapshot.playback.scrubId = 0;
    snapshot.playback.scrubRate = 0.0;
    snapshot.playback.positionSeconds = 2.49;
    client.processBinarySnapshot(snapshot);
    QVERIFY(!client.scrubbing());
    QVERIFY(!client.playbackClock()->advancing());
    QCOMPARE(clockPosition(client), 2.49);
    QCOMPARE(client.playbackClock()->state().epoch, epoch);
}

void BridgeClientTest::pendingSeekIgnoresStalePlaybackSnapshotUntilTargetArrives() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 10.0, 1)));
    QSignalSpy landed(&client, &BridgeClient::seekLanded);
    client.seek(30.0);
    client.seek(60.0);
    QVERIFY(client.m_pendingSeek);
    QCOMPARE(client.m_pendingSeekSerial, quint64{2});
    QCOMPARE(clockPosition(client), 60.0);
    QVERIFY(!client.playbackClock()->advancing());

    // Before the engine got the seek, however long it takes.
    auto snapshot = playbackSnapshot(path, 12.0, 1);
    client.processBinarySnapshot(snapshot);
    QVERIFY(client.m_pendingSeek);
    QCOMPARE(clockPosition(client), 60.0);

    // An older seek landed: the newer one still waits, and the landing is
    // not reported.
    snapshot = playbackSnapshot(path, 30.0, 1);
    snapshot.playback.seekSerial = 1;
    snapshot.playback.seekLandedSerial = 1;
    client.processBinarySnapshot(snapshot);
    QVERIFY(client.m_pendingSeek);
    QCOMPARE(clockPosition(client), 60.0);
    QCOMPARE(landed.count(), 0);

    // The pending seek landed; the pipeline has not resumed yet.
    snapshot = playbackSnapshot(path, 60.0, 1);
    snapshot.playback.positionAdvancing = false;
    snapshot.playback.seekSerial = 2;
    snapshot.playback.seekLandedSerial = 2;
    client.processBinarySnapshot(snapshot);
    QVERIFY(!client.m_pendingSeek);
    QCOMPARE(clockPosition(client), 60.0);
    QCOMPARE(landed.count(), 1);
    QCOMPARE(landed.first().first().toDouble(), 60.0);

    // Later snapshots carry the same landing and report nothing more.
    snapshot = playbackSnapshot(path, 60.5, 1);
    snapshot.playback.seekSerial = 2;
    snapshot.playback.seekLandedSerial = 2;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(std::abs(clockPosition(client) - 60.5) < 0.2);
    QVERIFY(client.playbackClock()->advancing());
    QCOMPARE(landed.count(), 1);
}

void BridgeClientTest::seekThatDoesNotLandReleasesThePlayhead() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 20.0, 1)));
    QSignalSpy landed(&client, &BridgeClient::seekLanded);
    client.seek(90.0);
    QCOMPARE(clockPosition(client), 90.0);

    // The engine is done with the seek without applying it, such as after
    // a failure; playback goes on where it was.
    auto snapshot = playbackSnapshot(path, 20.5, 1);
    snapshot.playback.seekSerial = 1;
    client.processBinarySnapshot(snapshot);
    QVERIFY(!client.m_pendingSeek);
    QVERIFY(std::abs(clockPosition(client) - 20.5) < 0.2);
    QCOMPARE(landed.count(), 0);
}

void BridgeClientTest::seekLandingElsewhereReanchorsThePlayhead() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.append(payload);
        return true;
    };
    const QString path = QStringLiteral("/music/track.dts");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 10.0, 1)));
    SpectrogramItem item;
    item.setDisplayMode(1); // Centered
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);

    client.seek(60.0);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(clockPosition(client), 60.0);
    QCOMPARE(item.m_positionSeconds, 60.0);
    const quint64 epoch = client.playbackClock()->state().epoch;
    QSignalSpy landed(&client, &BridgeClient::seekLanded);

    // The seek landed on the key frame before the target.
    auto snapshot = playbackSnapshot(path, 58.5, 1);
    snapshot.playback.positionAdvancing = false;
    snapshot.playback.seekSerial = 1;
    snapshot.playback.seekLandedSerial = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(clockPosition(client), 58.5);
    QCOMPARE(client.playbackClock()->state().epoch, epoch + 1);
    QCOMPARE(item.m_positionSeconds, 58.5);
    QCOMPARE(landed.count(), 1);
    QCOMPARE(landed.first().first().toDouble(), 58.5);
}

void BridgeClientTest::seekPublishesOptimisticPositionAndExtendsPendingWindow() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    bool accept = true;
    client.m_sendCommandOverride = [&sent, &accept](const QByteArray &payload) {
        sent.append(payload);
        return accept;
    };
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 12.0, 1)));

    client.seek(96.25);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first(),
             BinaryBridgeCodec::encodeCommandF64(BinaryBridgeCodec::CmdSeek, 96.25));
    // The clock shows the target at once, and holds it.
    QCOMPARE(clockPosition(client), 96.25);
    QCOMPARE(client.playbackClock()->positionText(), QStringLiteral("01:36"));
    QVERIFY(!client.playbackClock()->advancing());
    QVERIFY(client.m_pendingSeek);
    QCOMPARE(client.m_pendingSeekSerial, quint64(1));

    // Each seek sent gets the next serial, as the engine numbers them.
    client.seek(100.0);
    QCOMPARE(client.m_pendingSeekSerial, quint64(2));

    // A seek the bridge did not take moves nothing.
    accept = false;
    client.seek(120.0);
    QCOMPARE(sent.size(), 3);
    QCOMPARE(clockPosition(client), 100.0);
    QCOMPARE(client.m_pendingSeekSerial, quint64(2));
    QCOMPARE(client.m_seeksSent, quint64(2));

    // A stopped track is not seekable.
    accept = true;
    client.m_pendingSeek = false;
    client.m_playbackState = QStringLiteral("Stopped");
    client.seek(50.0);
    QCOMPARE(sent.size(), 3);
    QCOMPARE(clockPosition(client), 100.0);
    QVERIFY(!client.m_pendingSeek);
}

void BridgeClientTest::seekImmediatelyReanchorsRegisteredCenteredSpectrograms() {
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(
        playbackSnapshot(QStringLiteral("/music/track.flac"), 120.0, 1)));

    SpectrogramItem item;
    item.setDisplayMode(1); // Centered
    feedTrackData(item, 1);
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);
    QVERIFY(item.m_positionSeconds > 100.0);

    // A seek moves the centered viewport and playhead without waiting for
    // reset data, even to the start, which a gapless switch also reports.
    acceptCommands(client);
    client.seek(0.0);
    QVERIFY(!item.m_positionJumpHoldActive);
    QCOMPARE(item.m_positionSeconds, 0.0);
}

void BridgeClientTest::stopSnapshotReanchorsCenteredSpectrogramsToBeginning() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.0, 1)));

    SpectrogramItem item;
    item.setDisplayMode(1); // Centered
    feedTrackData(item, 1);
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);

    auto snapshot = playbackSnapshot(path, 0.0, 1);
    snapshot.playback.state = 0; // Stopped
    snapshot.playback.positionAdvancing = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    item.setPlaying(false);

    QCOMPARE(client.m_playbackState, QStringLiteral("Stopped"));
    QCOMPARE(clockPosition(client), 0.0);
    QVERIFY(!item.m_positionJumpHoldActive);
    QCOMPARE(item.m_positionSeconds, 0.0);

    // Playing again goes on from the beginning.
    item.setPlaying(true);
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 0.08, 1)));
    QVERIFY(!item.m_positionJumpHoldActive);
    QVERIFY(item.m_positionSeconds < 1.0);
}

void BridgeClientTest::stopSnapshotLeavesRollingSpectrogramsParked() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 120.0, 1)));

    SpectrogramItem item;
    item.setDisplayMode(0); // Rolling
    feedTrackData(item, 1);
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);

    auto snapshot = playbackSnapshot(path, 0.0, 1);
    snapshot.playback.state = 0; // Stopped
    snapshot.playback.positionAdvancing = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    item.setPlaying(false);

    // Rolling rings are write-order history; the decode worker restart on
    // the next play re-anchors them, so the playhead stays where it was.
    QVERIFY(item.m_positionJumpHoldActive);
    const double parked = item.m_positionSeconds;
    QVERIFY(parked >= 120.0);
    QCOMPARE(
        item.currentRenderPositionSecondsLocked(
            std::chrono::steady_clock::now() + std::chrono::seconds(5)),
        parked);
}

void BridgeClientTest::stopSnapshotClearsPendingSeekWindow() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 20.0, 1)));

    SpectrogramItem item;
    item.setDisplayMode(1); // Centered
    item.m_precomputedReady = true;
    item.setPlaying(true);
    item.setClock(client.playbackClock());
    client.registerSpectrogramItem(&item, 0);
    client.seek(96.0);
    QCOMPARE(item.m_positionSeconds, 96.0);

    auto snapshot = playbackSnapshot(path, 0.0, 1);
    snapshot.playback.state = 0; // Stopped
    snapshot.playback.positionAdvancing = false;
    QVERIFY(client.processBinarySnapshot(snapshot));

    // The stop ends the pending seek, whose target no longer applies.
    QVERIFY(!client.m_pendingSeek);
    QCOMPARE(clockPosition(client), 0.0);
    QCOMPARE(item.m_positionSeconds, 0.0);
}

void BridgeClientTest::aCenteredRingShowingTheWholeTrackSurvivesStopAndPlay() {
    // A centered view that shows the whole track, as it does fully zoomed
    // out, has every column of it. The backend keeps them when playback
    // stops and plays again, sending no reset, and the pane keeps them
    // too: nothing on the client's side of a stop or a replay clears its
    // ring, so the stopped view and the replay draw at once.
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    TestSpectrogramStops stops;
    stops.attach(client);
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 4.0, 1)));

    QQuickWindow window;
    window.resize(320, 100);
    SpectrogramItem pane(window.contentItem());
    pane.setWidth(320);
    pane.setHeight(100);
    pane.setDisplayMode(1); // Centered
    pane.setPlaying(true);
    pane.setClock(client.playbackClock());
    client.registerSpectrogramItem(&pane, 0);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(client.m_spectrogramActive);

    // The whole track: 300 columns, which the 320-pixel view shows at once.
    constexpr int trackColumns = 300;
    const auto feed = [&client](int columns, int start, bool reset) {
        QByteArray frame = makePrecomputedFrame(16, 1, columns, start, trackColumns, 1, 5);
        frame[47] = reset ? 1 : 0;
        frame[48] = reset ? 1 : 0;
        QVERIFY(client.parsePrecomputedSpectrogramFrame(frame).valid);
    };
    feed(0, 0, true);
    for (int start = 0; start < trackColumns; start += 50) {
        feed(50, start, false);
    }
    QVERIFY(ringHolds(pane, 0, trackColumns - 1, false));
    const qint64 committed = pane.m_ring.committedBytes();
    // Nothing waits for data: the view draws from the ring as it is.
    const auto drawsFromTheRing = [&pane]() {
        return pane.m_precomputedReady && !pane.m_awaitingWorkerReset
            && !pane.m_precomputedResetPending && !pane.m_seekFillActive
            && !pane.m_zoomFillActive;
    };
    QVERIFY(drawsFromTheRing());

    // Stop, as the backend reports it and the QML controller halts the
    // pane: the view goes back to the start.
    auto stopped = playbackSnapshot(path, 0.0, 1);
    stopped.playback.state = 0; // Stopped
    stopped.playback.positionAdvancing = false;
    QVERIFY(client.processBinarySnapshot(stopped));
    pane.setPlaying(false);
    pane.halt();
    QCoreApplication::processEvents();
    QCOMPARE(pane.m_positionSeconds, 0.0);
    QVERIFY(!pane.storageReleased());
    QVERIFY(ringHolds(pane, 0, trackColumns - 1, false));
    QCOMPARE(pane.m_ring.committedBytes(), committed);
    QCOMPARE(pane.m_precomputedCommittedGeneration, quint64(5));
    QVERIFY(drawsFromTheRing());

    // Play the track again from the start.
    pane.setPlaying(true);
    QVERIFY(client.processBinarySnapshot(playbackSnapshot(path, 0.04, 1)));
    QCoreApplication::processEvents();
    QVERIFY(!pane.m_positionJumpHoldActive);
    QVERIFY(pane.m_positionSeconds < 1.0);
    QVERIFY(ringHolds(pane, 0, trackColumns - 1, false));
    QCOMPARE(pane.m_ring.committedBytes(), committed);
    QCOMPARE(pane.m_precomputedCommittedGeneration, quint64(5));
    QVERIFY(drawsFromTheRing());
    QVERIFY(client.m_spectrogramActive);
    client.unregisterSpectrogramItem(&pane);
}

void BridgeClientTest::asyncImageFileDetailsRequestCachesAndSignals() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString sourcePath = tempDir.filePath(QStringLiteral("cover.png"));
    QImage image(128, 96, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(sourcePath, "PNG"));

    QSignalSpy detailsSpy(&client, SIGNAL(imageFileDetailsChanged(QString)));
    QVERIFY(client.cachedImageFileDetails(sourcePath).isEmpty());

    client.requestImageFileDetails(sourcePath);

    QTRY_VERIFY_WITH_TIMEOUT(detailsSpy.count() > 0, 3000);

    const QVariantMap result = client.cachedImageFileDetails(sourcePath);
    QCOMPARE(result.value(QStringLiteral("fileName")).toString(), QStringLiteral("cover.png"));
    QCOMPARE(result.value(QStringLiteral("width")).toInt(), 128);
    QCOMPARE(result.value(QStringLiteral("height")).toInt(), 96);
    QCOMPARE(result.value(QStringLiteral("format")).toString(), QStringLiteral("PNG"));
    QCOMPARE(result.value(QStringLiteral("path")).toString(), QFileInfo(sourcePath).canonicalFilePath());
    QCOMPARE(client.cachedImageFileDetails(CoverImageProvider::urlForPath(sourcePath)
                                           + QStringLiteral("#w=600&r=3")), result);
}

void BridgeClientTest::asyncImageFileDetailsAcceptsImageProviderUrl() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString sourcePath = tempDir.filePath(QStringLiteral("front #1? %20.png"));
    QImage image(80, 60, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(sourcePath, "PNG"));

    const QString providerUrl = CoverImageProvider::urlForPath(sourcePath, 9);
    QSignalSpy detailsSpy(&client, SIGNAL(imageFileDetailsChanged(QString)));

    client.requestImageFileDetails(providerUrl);

    QTRY_VERIFY_WITH_TIMEOUT(detailsSpy.count() > 0, 3000);

    const QVariantMap byLocalPath = client.cachedImageFileDetails(sourcePath);
    const QVariantMap byProviderUrl = client.cachedImageFileDetails(providerUrl);
    QCOMPARE(byLocalPath.value(QStringLiteral("fileName")).toString(), QStringLiteral("front #1? %20.png"));
    QCOMPARE(byLocalPath.value(QStringLiteral("width")).toInt(), 80);
    QCOMPARE(byLocalPath.value(QStringLiteral("height")).toInt(), 60);
    QCOMPARE(byProviderUrl, byLocalPath);
    QCOMPARE(byLocalPath.value(QStringLiteral("fileSizeBytes")).toLongLong(), QFileInfo(sourcePath).size());

    // A replacement can have a smaller stamp: it identifies the file, not its age.
    QImage replacement(240, 240, QImage::Format_RGB32);
    replacement.fill(Qt::red);
    QVERIFY(replacement.save(sourcePath, "PNG"));
    const QString nextUrl = CoverImageProvider::urlForPath(sourcePath, 4);
    QVERIFY(client.cachedImageFileDetails(nextUrl).isEmpty());
    client.requestImageFileDetails(nextUrl);
    QVERIFY(client.cachedImageFileDetails(nextUrl).isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(!client.cachedImageFileDetails(nextUrl).isEmpty(), 3000);
    const QVariantMap updated = client.cachedImageFileDetails(nextUrl);
    QCOMPARE(updated.value(QStringLiteral("width")).toInt(), 240);
    QCOMPARE(updated.value(QStringLiteral("height")).toInt(), 240);
    QCOMPARE(updated.value(QStringLiteral("fileSizeBytes")).toLongLong(), QFileInfo(sourcePath).size());
    QCOMPARE(client.cachedImageFileDetails(sourcePath), updated);
    const QString canonical = QFileInfo(sourcePath).canonicalFilePath();
    QCOMPARE(detailsSpy.last().at(0).toString(), canonical);

    // A dialog can still show the previous cover while the viewer follows
    // playback. Revisiting its revision must leave the viewer's details alone.
    client.requestImageFileDetails(providerUrl);
    QCOMPARE(client.cachedImageFileDetails(nextUrl), updated);
    QCOMPARE(client.cachedImageFileDetails(providerUrl), byLocalPath);

    // Complete two pending reads in reverse order without racing workers.
    const quint64 older = ++client.m_imageFileDetailsGeneration;
    const quint64 newer = ++client.m_imageFileDetailsGeneration;
    client.cacheImageFileDetails({canonical, 10}, {older, std::nullopt});
    client.cacheImageFileDetails({sourcePath, 11}, {newer, std::nullopt});
    client.applyImageFileDetailsResult({sourcePath, 11}, newer, updated);
    client.applyImageFileDetailsResult({canonical, 10}, older, byLocalPath);
    QCOMPARE(client.cachedImageFileDetails(CoverImageProvider::urlForPath(sourcePath, 11)), updated);
    QCOMPARE(client.cachedImageFileDetails(sourcePath), updated);
    QCOMPARE(client.cachedImageFileDetails(canonical), updated);
    QCOMPARE(client.cachedImageFileDetails(CoverImageProvider::urlForPath(canonical, 10)), byLocalPath);
}

// The album art viewer names where its image is from: the backend's cache
// of the art tracks embed, or a folder image.
void BridgeClientTest::imageFileDetailsTellEmbeddedCoversFromFolderImages() {
    BridgeClient client;
    isolateBridgeClient(client);

    // The test's own cache directory; see init().
    const QString cache = qEnvironmentVariable("XDG_CACHE_HOME");
    QVERIFY(!cache.isEmpty());
    const QString embeddedDir = QDir(cache).filePath(QStringLiteral("ferrous/embedded_covers"));
    QVERIFY(QDir().mkpath(embeddedDir));
    QTemporaryDir folder;
    QVERIFY(folder.isValid());

    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    const QString embedded = QDir(embeddedDir).filePath(QStringLiteral("0123abcd.png"));
    const QString folderImage = folder.filePath(QStringLiteral("cover.png"));
    // A folder whose name only starts like the cache's.
    const QString lookalikeDir = embeddedDir + QStringLiteral("-old");
    QVERIFY(QDir().mkpath(lookalikeDir));
    const QString lookalike = QDir(lookalikeDir).filePath(QStringLiteral("cover.png"));
    for (const QString &path : {embedded, folderImage, lookalike}) {
        QVERIFY(image.save(path, "PNG"));
    }

    QSignalSpy detailsSpy(&client, SIGNAL(imageFileDetailsChanged(QString)));
    client.requestImageFileDetails(embedded);
    client.requestImageFileDetails(QUrl::fromLocalFile(folderImage).toString());
    client.requestImageFileDetails(lookalike);
    QTRY_VERIFY_WITH_TIMEOUT(!client.cachedImageFileDetails(embedded).isEmpty()
                                 && !client.cachedImageFileDetails(folderImage).isEmpty()
                                 && !client.cachedImageFileDetails(lookalike).isEmpty(),
                             3000);

    const auto embeddedCover = [&client](const QString &path) {
        const QVariantMap details = client.cachedImageFileDetails(path);
        return details.contains(QStringLiteral("embeddedCover"))
            && details.value(QStringLiteral("embeddedCover")).toBool();
    };
    QVERIFY(embeddedCover(embedded));
    QVERIFY(!embeddedCover(folderImage));
    QVERIFY(client.cachedImageFileDetails(folderImage).contains(QStringLiteral("embeddedCover")));
    QVERIFY(!embeddedCover(lookalike));
}

void BridgeClientTest::itunesArtworkUrlRequestsLargestRendition_data() {
    QTest::addColumn<QString>("thumbnail");
    QTest::addColumn<QString>("expected");

    const QString thumb = QStringLiteral("https://is1-ssl.mzstatic.com/image/thumb/Music116/v4/aa/bb/cc");
    QTest::newRow("jpeg source")
        << thumb + QStringLiteral("/source.jpg/100x100bb.jpg")
        << thumb + QStringLiteral("/source.jpg/10000x10000-999.jpg");
    QTest::newRow("png source stays lossless")
        << thumb + QStringLiteral("/634904078164.png/100x100bb.jpg")
        << thumb + QStringLiteral("/634904078164.png/10000x10000-999.png");
    QTest::newRow("tiff source comes as jpeg")
        << thumb + QStringLiteral("/source.tif/100x100bb.jpg")
        << thumb + QStringLiteral("/source.tif/10000x10000-999.jpg");
    QTest::newRow("source without extension")
        << thumb + QStringLiteral("/source/100x100bb.jpg")
        << thumb + QStringLiteral("/source/10000x10000-999.jpg");
    QTest::newRow("keeps host, drops query")
        << QStringLiteral(" https://is4-ssl.mzstatic.com/image/thumb/Music/x.PNG/100x100bb.jpg?a=1 ")
        << QStringLiteral("https://is4-ssl.mzstatic.com/image/thumb/Music/x.PNG/10000x10000-999.png");
}

void BridgeClientTest::itunesArtworkUrlRequestsLargestRendition() {
    QFETCH(QString, thumbnail);
    QFETCH(QString, expected);
    QCOMPARE(BridgeClient::itunesArtworkUrl(thumbnail), expected);
}

// The label over the iTunes suggestions is their count alone, a label of
// its own (the dialog says after it, in plain words, when the full-size
// images download; one sentence held both).
void BridgeClientTest::itunesArtworkFoundTextIsPlainWords() {
    QCOMPARE(BridgeClient::itunesArtworkFoundText(1), QStringLiteral("1 suggestion"));
    QCOMPARE(BridgeClient::itunesArtworkFoundText(5), QStringLiteral("5 suggestions"));
    // Each suggestion's line before its image has come says so in plain
    // words, not "loads on preview/apply", with a one-character ellipsis
    // while it downloads.
    QCOMPARE(BridgeClient::itunesArtworkPendingDetailsText(),
             QStringLiteral("Its size and format show once you preview or apply it."));
    // One term for the image in the dialog, not "high-resolution artwork"
    // beside "Full-size images".
    QCOMPARE(BridgeClient::itunesArtworkLoadingDetailsText(), QStringLiteral("Loading full-size image\u2026"));
}

// A search that failed at a proxy says what refused or failed in plain
// words ("Proxy connection refused" was the transport's), and any other
// failure in the system's.
void BridgeClientTest::itunesSearchFailuresAtAProxyArePlainWords() {
    const QString system = QStringLiteral("Proxy connection refused");
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::ProxyConnectionRefusedError, system),
             QStringLiteral("The proxy refused the connection."));
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::ProxyConnectionClosedError, system),
             QStringLiteral("The proxy closed the connection."));
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::ProxyNotFoundError, system),
             QStringLiteral("The proxy server couldn\u2019t be found."));
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::ProxyTimeoutError, system),
             QStringLiteral("The proxy didn\u2019t respond in time."));
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::ProxyAuthenticationRequiredError, system),
             QStringLiteral("The proxy asks for a user name and password."));
    QCOMPARE(BridgeClient::itunesSearchFailureText(QNetworkReply::HostNotFoundError, QStringLiteral("Host not found")),
             QStringLiteral("Host not found"));
}

void BridgeClientTest::itunesArtworkUrlRejectsUnexpectedSources_data() {
    QTest::addColumn<QString>("thumbnail");

    QTest::newRow("empty") << QString();
    QTest::newRow("http")
        << QStringLiteral("http://is1-ssl.mzstatic.com/image/thumb/Music116/v4/aa/source.jpg/100x100bb.jpg");
    QTest::newRow("lookalike host")
        << QStringLiteral("https://mzstatic.com.evil.test/image/thumb/Music116/source.jpg/100x100bb.jpg");
    QTest::newRow("other host")
        << QStringLiteral("https://evil.test/image/thumb/Music116/source.jpg/100x100bb.jpg");
    QTest::newRow("not a thumbnail")
        << QStringLiteral("https://is1-ssl.mzstatic.com/other/path/100x100bb.jpg");
    QTest::newRow("local file")
        << QStringLiteral("file:///image/thumb/Music116/source.jpg/100x100bb.jpg");
}

void BridgeClientTest::itunesArtworkUrlRejectsUnexpectedSources() {
    QFETCH(QString, thumbnail);
    QVERIFY(BridgeClient::itunesArtworkUrl(thumbnail).isEmpty());
}

void BridgeClientTest::itunesRectangularArtworkRowUsesNormalizedFileDetails() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    client.m_itunesArtworkTempDir =
        std::make_unique<QTemporaryDir>(tempDir.filePath(QStringLiteral("itunes-artwork-XXXXXX")));
    QVERIFY(client.m_itunesArtworkTempDir->isValid());

    const QString sourcePath = tempDir.filePath(QStringLiteral("rect.jpg"));
    QImage image(300, 200, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(sourcePath, "JPG", 95));

    BridgeClient::ItunesArtworkCandidate candidate;
    candidate.albumTitle = QStringLiteral("Album");
    candidate.artistName = QStringLiteral("Artist");
    candidate.assetUrl = QUrl::fromLocalFile(sourcePath).toString();
    client.m_itunesArtworkCandidates.push_back(candidate);

    QVariantMap row;
    row.insert(QStringLiteral("albumTitle"), candidate.albumTitle);
    row.insert(QStringLiteral("artistName"), candidate.artistName);
    row.insert(QStringLiteral("previewSource"), QString());
    row.insert(QStringLiteral("normalizedPath"), QString());
    row.insert(QStringLiteral("normalizedUrl"), QString());
    row.insert(QStringLiteral("downloadPath"), QString());
    row.insert(QStringLiteral("assetLoading"), false);
    row.insert(QStringLiteral("assetReady"), false);
    row.insert(QStringLiteral("assetError"), QString());
    client.m_itunesArtworkResults.push_back(row);
    client.m_itunesArtworkGeneration = 1;

    QSignalSpy artworkSpy(&client, SIGNAL(itunesArtworkChanged()));
    client.startItunesArtworkAssetDownload(0);

    QTRY_VERIFY_WITH_TIMEOUT(artworkSpy.count() > 0, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(client.itunesArtworkResultAt(0).value(QStringLiteral("assetReady")).toBool(), 3000);

    const QVariantMap result = client.itunesArtworkResultAt(0);
    const QString normalizedPath = result.value(QStringLiteral("normalizedPath")).toString();
    const QString downloadPath = result.value(QStringLiteral("downloadPath")).toString();
    QVERIFY(!normalizedPath.isEmpty());
    QVERIFY(!downloadPath.isEmpty());
    QVERIFY(normalizedPath != downloadPath);

    const QFileInfo normalizedInfo(normalizedPath);
    const QFileInfo downloadInfo(downloadPath);
    QVERIFY(normalizedInfo.exists());
    QVERIFY(downloadInfo.exists());
    QCOMPARE(result.value(QStringLiteral("fileName")).toString(), normalizedInfo.fileName());
    QCOMPARE(result.value(QStringLiteral("fileSizeBytes")).toLongLong(), normalizedInfo.size());
    QVERIFY(result.value(QStringLiteral("fileSizeBytes")).toLongLong() != downloadInfo.size());
    QCOMPARE(result.value(QStringLiteral("path")).toString(), normalizedInfo.canonicalFilePath());
}

void BridgeClientTest::itunesSquareArtworkReuseSkipsRedundantNormalization() {
    BridgeClient client;
    isolateBridgeClient(client);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    client.m_itunesArtworkTempDir =
        std::make_unique<QTemporaryDir>(tempDir.filePath(QStringLiteral("itunes-artwork-XXXXXX")));
    QVERIFY(client.m_itunesArtworkTempDir->isValid());

    const QString sourcePath = tempDir.filePath(QStringLiteral("square.jpg"));
    QImage image(300, 300, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(sourcePath, "JPG", 95));

    BridgeClient::ItunesArtworkCandidate candidate;
    candidate.albumTitle = QStringLiteral("Album");
    candidate.artistName = QStringLiteral("Artist");
    candidate.assetUrl = QUrl::fromLocalFile(sourcePath).toString();
    client.m_itunesArtworkCandidates.push_back(candidate);

    QVariantMap row;
    row.insert(QStringLiteral("albumTitle"), candidate.albumTitle);
    row.insert(QStringLiteral("artistName"), candidate.artistName);
    row.insert(QStringLiteral("previewSource"), QString());
    row.insert(QStringLiteral("normalizedPath"), QString());
    row.insert(QStringLiteral("normalizedUrl"), QString());
    row.insert(QStringLiteral("downloadPath"), QString());
    row.insert(QStringLiteral("assetLoading"), false);
    row.insert(QStringLiteral("assetReady"), false);
    row.insert(QStringLiteral("assetError"), QString());
    client.m_itunesArtworkResults.push_back(row);
    client.m_itunesArtworkGeneration = 1;

    QSignalSpy artworkSpy(&client, SIGNAL(itunesArtworkChanged()));
    client.startItunesArtworkAssetDownload(0);

    QTRY_VERIFY_WITH_TIMEOUT(artworkSpy.count() > 0, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(client.itunesArtworkResultAt(0).value(QStringLiteral("assetReady")).toBool(), 3000);

    const QVariantMap result = client.itunesArtworkResultAt(0);
    const QString normalizedPath = result.value(QStringLiteral("normalizedPath")).toString();
    const QString downloadPath = result.value(QStringLiteral("downloadPath")).toString();
    QVERIFY(!normalizedPath.isEmpty());
    QVERIFY(!downloadPath.isEmpty());
    QCOMPARE(normalizedPath, downloadPath);
    QCOMPARE(result.value(QStringLiteral("fileSizeBytes")).toLongLong(), QFileInfo(normalizedPath).size());
}

namespace {

// An image of `size` in `color`, encoded as `format`.
QByteArray encodedImage(const QSize &size, const QColor &color, const char *format) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return bytes;
}

// A reply with `data`, which finishes when the test says or at once.
class FakeNetworkReply final : public QNetworkReply {
public:
    FakeNetworkReply(const QNetworkRequest &request, QByteArray data, QObject *parent)
        : QNetworkReply(parent), m_data(std::move(data)) {
        setRequest(request);
        setUrl(request.url());
        setOperation(QNetworkAccessManager::GetOperation);
        open(QIODevice::ReadOnly);
        if (m_data.isEmpty()) {
            setError(ContentNotFoundError, QStringLiteral("Not found"));
        }
    }

    // With `chunk`, the data comes in reads of that size, without a
    // length, as a chunked answer's does, until it is all there or aborted.
    void finishNow(qint64 chunk = 0) {
        if (isFinished()) {
            return;
        }
        if (error() == NoError && chunk > 0) {
            const QByteArray data = std::exchange(m_data, {});
            for (qint64 at = 0; at < data.size() && !isFinished(); at += chunk) {
                m_data += data.mid(at, chunk);
                m_received = std::min(at + chunk, qint64(data.size()));
                // Qt chokes downloadProgress to one in 100 ms, so a fast
                // answer may say it only for its first read.
                if (at == 0) {
                    emit downloadProgress(m_received, -1);
                }
                if (!isFinished()) {
                    emit readyRead();
                }
            }
            if (isFinished()) {
                return;
            }
        }
        setFinished(true);
        if (error() != NoError) {
            emit errorOccurred(error());
        } else {
            emit downloadProgress(m_data.size(), m_data.size());
            emit readyRead();
        }
        emit finished();
    }

    // What the reply had received when it finished, in reads.
    qint64 delivered() const { return m_received; }
    bool aborted() const { return error() == OperationCanceledError; }

    void abort() override {
        if (isFinished()) {
            return;
        }
        m_data.clear();
        setError(OperationCanceledError, QStringLiteral("Operation canceled"));
        setFinished(true);
        emit errorOccurred(OperationCanceledError);
        emit finished();
    }

    qint64 bytesAvailable() const override { return m_data.size() - m_read + QIODevice::bytesAvailable(); }
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *data, qint64 maxSize) override {
        const qint64 count = std::min(maxSize, qint64(m_data.size()) - m_read);
        if (count <= 0) {
            return isFinished() ? -1 : 0;
        }
        std::memcpy(data, m_data.constData() + m_read, size_t(count));
        m_read += count;
        return count;
    }

private:
    QByteArray m_data;
    qint64 m_read{0};
    qint64 m_received{0};
};

// iTunes, answered in the process: the search finds three albums with
// Apple's thumbnail URLs and one whose artwork is elsewhere; Apple's image
// CDN has a 600 px preview, each in a colour of its own, and the full-size
// image. Records each request. With `holdPreviews`, a preview's reply
// finishes when the test releases it.
class FakeItunesNetwork final : public QNetworkAccessManager {
public:
    static QString thumbnail(int album) {
        return QStringLiteral("https://is1-ssl.mzstatic.com/image/thumb/Music/v4/a%1/source.jpg/100x100bb.jpg")
            .arg(album);
    }
    static QString preview(int album) {
        return QStringLiteral("https://is1-ssl.mzstatic.com/image/thumb/Music/v4/a%1/source.jpg/600x600bb.jpg")
            .arg(album);
    }
    static QColor previewColor(int album) { return QColor::fromHsv(album * 90, 200, 200); }

    QStringList requests;
    QList<QPointer<FakeNetworkReply>> heldPreviews;
    bool holdPreviews{false};
    QByteArray oversizedPreview;
    // The size of a preview's reads; 0: all at once, with its length.
    qint64 previewChunk{0};
    // Each finished preview's reply: whether it was aborted, and what it
    // had received in reads.
    QList<std::pair<bool, qint64>> finishedPreviews;

    QStringList previewRequests() const {
        QStringList found;
        for (const QString &url : requests) {
            if (url.endsWith(QStringLiteral("/600x600bb.jpg"))) {
                found << url;
            }
        }
        return found;
    }

protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override {
        const QUrl url = request.url();
        requests << url.toString();
        QByteArray data;
        bool previewReply = false;
        if (url.host() == QStringLiteral("itunes.apple.com") && url.path() == QStringLiteral("/search")) {
            QJsonArray results;
            for (int album = 0; album < 3; ++album) {
                results.append(QJsonObject{{QStringLiteral("collectionId"), 100 + album},
                                           {QStringLiteral("collectionName"), QStringLiteral("Album %1").arg(album)},
                                           {QStringLiteral("artistName"), QStringLiteral("Someone Else")},
                                           {QStringLiteral("artworkUrl100"), thumbnail(album)}});
            }
            results.append(QJsonObject{{QStringLiteral("collectionId"), 199},
                                       {QStringLiteral("collectionName"), QStringLiteral("Album")},
                                       {QStringLiteral("artistName"), QStringLiteral("Someone Else")},
                                       {QStringLiteral("artworkUrl100"),
                                        QStringLiteral("https://example.invalid/image/thumb/a/100x100bb.jpg")}});
            data = QJsonDocument(QJsonObject{{QStringLiteral("results"), results}}).toJson();
        } else if (url.host() == QStringLiteral("is1-ssl.mzstatic.com")) {
            for (int album = 0; album < 3; ++album) {
                if (url.toString() == preview(album)) {
                    previewReply = true;
                    data = oversizedPreview.isEmpty()
                        ? encodedImage(QSize(600, 600), previewColor(album), "JPG") : oversizedPreview;
                } else if (url.path().contains(QStringLiteral("/a%1/source.jpg/10000x10000-999.jpg").arg(album))) {
                    data = encodedImage(QSize(64, 64), previewColor(album), "JPG");
                }
            }
        }
        auto *reply = new FakeNetworkReply(request, data, this);
        if (previewReply && holdPreviews) {
            heldPreviews << reply;
        } else {
            const qint64 chunk = previewReply ? previewChunk : 0;
            QMetaObject::invokeMethod(reply, [reply, chunk]() { reply->finishNow(chunk); }, Qt::QueuedConnection);
        }
        if (previewReply) {
            // Before the client's own, which deletes the reply.
            connect(reply, &QNetworkReply::finished, this, [this, reply]() {
                finishedPreviews << std::make_pair(reply->aborted(), reply->delivered());
            });
        }
        return reply;
    }
};

// A track playing from `path` on the album "Album" by "Artist".
BinaryBridgeCodec::DecodedSnapshot playingAlbum(const QString &path) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = path;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = path;
    snapshot.metadata.title = QStringLiteral("Song");
    snapshot.metadata.artist = QStringLiteral("Artist");
    snapshot.metadata.album = QStringLiteral("Album");
    return snapshot;
}

// An engine as the app's: it loads nothing from the network, and has the
// iTunes previews of `client`. Records what it refused.
struct PreviewEngine {
    explicit PreviewEngine(BridgeClient &client)
        : localOnly([this](const QString &message) {
              QMutexLocker locker(&mutex);
              refused << message;
          }) {
        engine.setNetworkAccessManagerFactory(&localOnly);
        engine.addImageProvider(ItunesPreviewStore::providerName(),
                                new ItunesPreviewImageProvider(client.itunesArtworkPreviews()));
    }
    // A new image, at 32 px, without the engine's cache, so each source is
    // loaded anew.
    std::unique_ptr<QObject> image() {
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nImage { asynchronous: true; cache: false; "
                          "sourceSize.width: 32; sourceSize.height: 32 }",
                          QUrl());
        return std::unique_ptr<QObject>(component.create());
    }
    QStringList refusals() {
        QMutexLocker locker(&mutex);
        return refused;
    }

    QMutex mutex;
    QStringList refused;
    // Before the engine, which asks it from its threads until it goes.
    LocalOnlyNetworkAccessFactory localOnly;
    QQmlEngine engine;
};

// The status of `image` once it has loaded `source` or failed: Image.Ready
// (1) or Image.Error (3); still loading (2) after 5 s.
int loadedStatus(QObject *image, const QString &source) {
    image->setProperty("source", QUrl(source));
    const bool settled = QTest::qWaitFor([image]() {
        const int status = image->property("status").toInt();
        return status == 1 || status == 3;
    }, 5000);
    return settled ? image->property("status").toInt() : 2;
}

} // namespace

void BridgeClientTest::itunesArtworkPreviewUrlIsCheckedAsTheFullSizeOne_data() {
    QTest::addColumn<QString>("thumbnail");
    QTest::addColumn<QString>("expected");

    const QString thumb = QStringLiteral("https://is1-ssl.mzstatic.com/image/thumb/Music116/v4/aa/bb/cc");
    QTest::newRow("600 px of the thumbnail")
        << thumb + QStringLiteral("/source.jpg/100x100bb.jpg") << thumb + QStringLiteral("/source.jpg/600x600bb.jpg");
    QTest::newRow("drops user, query and fragment")
        << QStringLiteral(" https://me@is4-ssl.mzstatic.com/image/thumb/Music/x.png/100x100bb.jpg?a=1#b ")
        << QStringLiteral("https://is4-ssl.mzstatic.com/image/thumb/Music/x.png/600x600bb.jpg");
    QTest::newRow("only the image's name changes")
        << thumb + QStringLiteral("/100x100bb/100x100bb.jpg") << thumb + QStringLiteral("/100x100bb/600x600bb.jpg");
    // Each source that the full-size image refuses.
    QTest::newRow("empty") << QString() << QString();
    QTest::newRow("http")
        << QStringLiteral("http://is1-ssl.mzstatic.com/image/thumb/Music116/v4/aa/source.jpg/100x100bb.jpg")
        << QString();
    QTest::newRow("lookalike host")
        << QStringLiteral("https://mzstatic.com.evil.test/image/thumb/Music116/source.jpg/100x100bb.jpg")
        << QString();
    QTest::newRow("other host")
        << QStringLiteral("https://evil.test/image/thumb/Music116/source.jpg/100x100bb.jpg") << QString();
    QTest::newRow("not a thumbnail")
        << QStringLiteral("https://is1-ssl.mzstatic.com/other/path/100x100bb.jpg") << QString();
    QTest::newRow("local file")
        << QStringLiteral("file:///image/thumb/Music116/source.jpg/100x100bb.jpg") << QString();
}

void BridgeClientTest::itunesArtworkPreviewUrlIsCheckedAsTheFullSizeOne() {
    QFETCH(QString, thumbnail);
    QFETCH(QString, expected);
    QCOMPARE(BridgeClient::itunesArtworkPreviewUrl(thumbnail), expected);
    QCOMPARE(BridgeClient::itunesArtworkPreviewUrl(thumbnail).isEmpty(),
             BridgeClient::itunesArtworkUrl(thumbnail).isEmpty());
}

// The store answers each waiter once: with the preview when it has it or
// it comes, and with nothing for another search, a failed fetch, a reset;
// a cancelled waiter never.
void BridgeClientTest::itunesPreviewStoreAnswersEachWaiterOnce() {
    ItunesPreviewStore store;
    QList<std::pair<quint64, int>> fetched;
    store.setFetch([&fetched](quint64 generation, int index) { fetched.push_back({generation, index}); });
    store.reset(4);
    QStringList answers;
    const auto waiter = [&answers](const QString &name) {
        return [&answers, name](const QByteArray &bytes) {
            answers << name + QLatin1Char('=') + QString::fromLatin1(bytes);
        };
    };

    // A waiter waits, and the fetch is asked for.
    const quint64 first = store.request(4, 2, waiter(QStringLiteral("first")));
    const quint64 second = store.request(4, 2, waiter(QStringLiteral("second")));
    QVERIFY(first != 0 && second != 0 && first != second);
    QCOMPARE(fetched, (QList<std::pair<quint64, int>>{{4, 2}, {4, 2}}));
    QVERIFY(answers.isEmpty());
    QVERIFY(store.cancel(second));
    QVERIFY(!store.cancel(second));
    store.deliver(4, 2, "png");
    QCOMPARE(answers, QStringList{QStringLiteral("first=png")});
    QVERIFY(!store.cancel(first));
    // Then at once, from the store.
    QCOMPARE(store.request(4, 2, waiter(QStringLiteral("held"))), quint64(0));
    QCOMPARE(answers.last(), QStringLiteral("held=png"));
    QCOMPARE(fetched.size(), 2);
    // Another search's: nothing, at once, and no fetch.
    QCOMPARE(store.request(3, 2, waiter(QStringLiteral("old"))), quint64(0));
    QCOMPARE(answers.last(), QStringLiteral("old="));
    store.deliver(3, 1, "stale");
    QCOMPARE(store.heldCount(), 1);
    // A failed fetch answers nothing and keeps nothing.
    store.request(4, 1, waiter(QStringLiteral("failed")));
    store.deliver(4, 1, {});
    QCOMPARE(answers.last(), QStringLiteral("failed="));
    QCOMPARE(store.heldCount(), 1);
    // A reset answers who waits with nothing and drops the previews.
    store.request(4, 0, waiter(QStringLiteral("reset")));
    store.reset(5);
    QCOMPARE(answers.last(), QStringLiteral("reset="));
    QCOMPARE(store.heldCount(), 0);
    store.deliver(4, 0, "late");
    QCOMPARE(store.heldCount(), 0);
    QCOMPARE(answers.size(), 5);

    quint64 generation = 0;
    int index = -1;
    QVERIFY(ItunesPreviewStore::parseId(QStringLiteral("5/12"), &generation, &index));
    QCOMPARE(generation, quint64(5));
    QCOMPARE(index, 12);
    QCOMPARE(ItunesPreviewStore::urlFor(5, 12), QStringLiteral("image://itunes-previews/5/12"));
    for (const QString &id : {QStringLiteral("5"), QStringLiteral("/1"), QStringLiteral("5/-1"),
                              QStringLiteral("a/1"), QStringLiteral("5/1x")}) {
        QVERIFY2(!ItunesPreviewStore::parseId(id, &generation, &index), qPrintable(id));
    }
}

// The iTunes previews come from the app's own requests to Apple's image
// CDN, each when the engine first shows it, and the engine, which fetches
// nothing itself, shows them through the app's image provider; the
// full-size image comes as a local file, which the engine reads, and
// applying it asks the backend for it. Nothing here leaves the process.
void BridgeClientTest::itunesPreviewsComeFromTheAppAndTheEngineFetchesNothing() {
    BridgeClient client;
    isolateBridgeClient(client);
    auto *network = new FakeItunesNetwork;
    client.m_itunesArtworkNetwork.reset(network);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    client.m_itunesArtworkTempDir =
        std::make_unique<QTemporaryDir>(dir.filePath(QStringLiteral("itunes-artwork-XXXXXX")));
    const QString track = dir.filePath(QStringLiteral("a.flac"));
    {
        QFile file(track);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("stub"), qint64(4));
    }
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    QVERIFY(client.processBinarySnapshot(playingAlbum(track)));

    client.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    // The album whose artwork is elsewhere is no suggestion.
    const QVariantList rows = client.itunesArtworkResults();
    QCOMPARE(rows.size(), 3);
    const quint64 generation = client.m_itunesArtworkGeneration;
    for (int i = 0; i < rows.size(); ++i) {
        QCOMPARE(rows[i].toMap().value(QStringLiteral("previewSource")).toString(),
                 ItunesPreviewStore::urlFor(generation, i));
    }
    // None fetched before the engine shows one.
    QVERIFY(network->previewRequests().isEmpty());
    const QString album = rows[1].toMap().value(QStringLiteral("albumTitle")).toString();
    const int albumNumber = album.right(1).toInt();
    QCOMPARE(album, QStringLiteral("Album %1").arg(albumNumber));

    PreviewEngine preview(client);
    std::unique_ptr<QObject> image = preview.image();
    QVERIFY(image != nullptr);
    const QString previewSource = rows[1].toMap().value(QStringLiteral("previewSource")).toString();
    QCOMPARE(loadedStatus(image.get(), previewSource), 1);
    // Decoded at the size the engine asks for.
    QCOMPARE(image->property("implicitWidth").toReal(), 32.0);
    QCOMPARE(network->previewRequests(), QStringList{FakeItunesNetwork::preview(albumNumber)});
    const QByteArray held = client.itunesArtworkPreviews()->held(1);
    // The album's own, within what JPEG keeps of its hue.
    QVERIFY(std::abs(QImage::fromData(held).pixelColor(300, 300).hue()
                     - FakeItunesNetwork::previewColor(albumNumber).hue()) < 20);
    // Shown again, it comes from the store.
    std::unique_ptr<QObject> again = preview.image();
    QCOMPARE(loadedStatus(again.get(), previewSource), 1);
    QCOMPARE(network->previewRequests().size(), 1);

    // Preview and Apply first fetch the full-size image, a local file then,
    // which the engine reads.
    client.prepareItunesArtworkSuggestion(1);
    QTRY_VERIFY_WITH_TIMEOUT(client.itunesArtworkResultAt(1).value(QStringLiteral("assetReady")).toBool(), 5000);
    const QVariantMap ready = client.itunesArtworkResultAt(1);
    const QString local = ready.value(QStringLiteral("previewSource")).toString();
    QVERIFY2(QUrl(local).isLocalFile(), qPrintable(local));
    QCOMPARE(loadedStatus(image.get(), local), 1);
    QTRY_VERIFY(!client.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString().isEmpty());
    client.applyItunesArtworkSuggestion(1);
    QCOMPARE(sent, (QList<QByteArray>{BinaryBridgeCodec::encodeCommandApplyAlbumArt(
                       track, ready.value(QStringLiteral("normalizedPath")).toString(),
                       client.m_itunesArtworkTarget.value(QStringLiteral("revision")).toString())}));

    // The engine refuses the preview's own URL, and nothing is fetched.
    const int requests = network->requests.size();
    QCOMPARE(loadedStatus(image.get(), FakeItunesNetwork::preview(0)), 3);
    QCOMPARE(network->requests.size(), requests);
    QCOMPARE(preview.refusals(), QStringList{LocalOnlyNetworkAccessFactory::refusalMessage(
                                     QUrl(FakeItunesNetwork::preview(0)))});

    // Closing drops the previews: their URLs show nothing.
    client.clearItunesArtworkSuggestions();
    QCOMPARE(client.itunesArtworkPreviews()->heldCount(), 0);
    QCOMPARE(loadedStatus(image.get(), rows[0].toMap().value(QStringLiteral("previewSource")).toString()), 3);
    QCOMPARE(network->requests.size(), requests);
}

// A preview that comes after its search has gone, or is larger than any
// preview, is kept for no row; the engine's image shows nothing.
void BridgeClientTest::aStaleOrOversizedItunesPreviewShowsNothing() {
    BridgeClient client;
    isolateBridgeClient(client);
    auto *network = new FakeItunesNetwork;
    client.m_itunesArtworkNetwork.reset(network);
    network->holdPreviews = true;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(client.processBinarySnapshot(playingAlbum(dir.filePath(QStringLiteral("a.flac")))));
    PreviewEngine preview(client);

    // Stale: the dialog closes while the preview downloads.
    client.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    std::unique_ptr<QObject> image = preview.image();
    QVERIFY(image != nullptr);
    const QString pending = client.itunesArtworkResultAt(0).value(QStringLiteral("previewSource")).toString();
    image->setProperty("source", QUrl(pending));
    QTRY_COMPARE(network->heldPreviews.size(), 1);
    // Its redirects stay on Apple's host, and Qt buffers no more of it than
    // the cap and a byte.
    QCOMPARE(network->heldPreviews.first()->request().attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(),
             int(QNetworkRequest::SameOriginRedirectPolicy));
    QCOMPARE(network->heldPreviews.first()->readBufferSize(), qint64(1024 * 1024 + 1));
    QCOMPARE(image->property("status").toInt(), 2);
    client.clearItunesArtworkSuggestions();
    // Cancelled with its search, and the engine's image is answered.
    QTRY_COMPARE(image->property("status").toInt(), 3);
    QVERIFY(network->heldPreviews.first() == nullptr || network->heldPreviews.first()->isFinished());
    QCOMPARE(client.itunesArtworkPreviews()->heldCount(), 0);

    // Oversized: the reply is dropped, and the row shows no preview.
    network->holdPreviews = false;
    network->oversizedPreview = QByteArray(2 * 1024 * 1024, 'x');
    client.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    const QString source = client.itunesArtworkResultAt(0).value(QStringLiteral("previewSource")).toString();
    QCOMPARE(loadedStatus(image.get(), source), 3);
    QCOMPARE(client.itunesArtworkPreviews()->heldCount(), 0);
    // Also one that comes without a length, in reads: it is dropped as it
    // passes the cap, not once it has all come.
    network->previewChunk = 256 * 1024;
    client.searchCurrentTrackArtworkSuggestions();
    QTRY_VERIFY_WITH_TIMEOUT(!client.itunesArtworkLoading(), 10000);
    network->finishedPreviews.clear();
    const QString chunked = client.itunesArtworkResultAt(0).value(QStringLiteral("previewSource")).toString();
    QCOMPARE(loadedStatus(image.get(), chunked), 3);
    QCOMPARE(network->finishedPreviews.size(), 1);
    QVERIFY(network->finishedPreviews.first().first);
    QVERIFY(network->finishedPreviews.first().second <= 1024 * 1024 + network->previewChunk);
    QCOMPARE(client.itunesArtworkPreviews()->heldCount(), 0);
    // A preview that is no JPEG or PNG image shows nothing either.
    QString error;
    QVERIFY(ItunesPreviewResponse::decode(QByteArray("<svg/>"), QSize(32, 32), &error).isNull());
    QVERIFY(!error.isEmpty());
    QVERIFY(preview.refusals().isEmpty());
}

void BridgeClientTest::trackOnlySnapshotSetsTrackFlagOnly() {
    BridgeClient client;
    isolateBridgeClient(client);

    // Pre-populate a playing track so the snapshot changes metadata fields.
    client.m_playbackState = QStringLiteral("Playing");
    client.m_currentTrackPath = QStringLiteral("/music/old.flac");
    client.m_currentTrackTitle = QStringLiteral("Old Title");
    client.m_currentTrackArtist = QStringLiteral("Old Artist");
    client.m_playingQueueIndex = 0;

    // Build a snapshot that changes both identity (path/index) and metadata.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1; // Playing
    snapshot.playback.currentQueueIndex = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/new.flac");

    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = QStringLiteral("/music/new.flac");
    snapshot.metadata.title = QStringLiteral("New Title");
    snapshot.metadata.artist = QStringLiteral("New Artist");
    snapshot.metadata.album = QStringLiteral("New Album");

    // Reset poll flags before processing.
    client.m_pollPlaybackChanged = false;
    client.m_pollTrackIdentityChanged = false;
    client.m_pollTrackMetadataChanged = false;
    client.m_pollSnapshotChanged = false;

    QVERIFY(client.processBinarySnapshot(snapshot));

    // Both identity and metadata changed, neither is a snapshot-level change.
    QVERIFY(client.m_pollTrackIdentityChanged);
    QVERIFY(client.m_pollTrackMetadataChanged);
    QVERIFY(!client.m_pollSnapshotChanged);
}

void BridgeClientTest::gaplessHandoffSetsIdentityFlagBeforeMetadata() {
    BridgeClient client;
    isolateBridgeClient(client);

    // Pre-populate a playing track with metadata.
    // m_currentTrackFormatLabel must be pre-set because processBinarySnapshot
    // falls back to formatLabelFromPath(currentPath) when the existing label
    // is empty. Without this, phase 1 would derive "FLAC" from the new path
    // and set the metadata flag.
    client.m_playbackState = QStringLiteral("Playing");
    client.m_currentTrackPath = QStringLiteral("/music/old.flac");
    client.m_currentTrackTitle = QStringLiteral("Old Title");
    client.m_currentTrackArtist = QStringLiteral("Old Artist");
    client.m_currentTrackFormatLabel = QStringLiteral("FLAC");
    client.m_playingQueueIndex = 0;

    // Phase 1: Gapless handoff — path/index advance, metadata still for OLD track.
    // The backend preserves old metadata until the metadata worker catches up.
    // sourcePath = old path, so metadataSourcePath != currentPath and metadata
    // fields are ignored by processBinarySnapshot.
    BinaryBridgeCodec::DecodedSnapshot handoff;
    handoff.playback.present = true;
    handoff.playback.state = 1; // Playing
    handoff.playback.currentQueueIndex = 1;
    handoff.playback.currentPath = QStringLiteral("/music/new.flac");

    handoff.metadata.present = true;
    handoff.metadata.sourcePath = QStringLiteral("/music/old.flac"); // stale source
    handoff.metadata.title = QStringLiteral("Old Title");
    handoff.metadata.artist = QStringLiteral("Old Artist");

    client.m_pollTrackIdentityChanged = false;
    client.m_pollTrackMetadataChanged = false;
    client.m_pollSnapshotChanged = false;

    QVERIFY(client.processBinarySnapshot(handoff));
    QVERIFY(client.m_pollTrackIdentityChanged);
    QVERIFY(!client.m_pollTrackMetadataChanged);  // metadata unchanged
    // Until the new track's own text is known, the old track's stays whole.
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("Old Title"));
    QCOMPARE(client.currentTrackArtist(), QStringLiteral("Old Artist"));

    // Phase 2: Metadata worker delivers new metadata, same path/index.
    // sourcePath now matches currentPath, so metadata fields ARE applied.
    BinaryBridgeCodec::DecodedSnapshot metaUpdate;
    metaUpdate.playback.present = true;
    metaUpdate.playback.state = 1;
    metaUpdate.playback.currentQueueIndex = 1;
    metaUpdate.playback.currentPath = QStringLiteral("/music/new.flac");

    metaUpdate.metadata.present = true;
    metaUpdate.metadata.sourcePath = QStringLiteral("/music/new.flac");
    metaUpdate.metadata.title = QStringLiteral("New Title");
    metaUpdate.metadata.artist = QStringLiteral("New Artist");
    metaUpdate.metadata.album = QStringLiteral("New Album");

    client.m_pollTrackIdentityChanged = false;
    client.m_pollTrackMetadataChanged = false;

    QVERIFY(client.processBinarySnapshot(metaUpdate));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("New Title"));
    QVERIFY(!client.m_pollTrackIdentityChanged);  // identity unchanged
    QVERIFY(client.m_pollTrackMetadataChanged);
}

namespace {

BinaryBridgeCodec::DecodedSnapshot playingWithCover(
    const QString &trackPath, const QString &coverPath, quint64 coverStamp) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = trackPath;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = trackPath;
    snapshot.metadata.coverPath = coverPath;
    snapshot.metadata.coverStamp = coverStamp;
    return snapshot;
}

} // namespace

void BridgeClientTest::trackCoverIsTheBackendsChoiceWithItsStamp() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString track = QStringLiteral("/music/Album/01.flac");
    const QString cover = QStringLiteral("/music/Album/cover.jpg");

    QVERIFY(client.processBinarySnapshot(playingWithCover(track, cover, 5)));
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/Album/cover.jpg#v=5"));

    // The image was replaced at the same path: a new URL, which QML loads.
    client.m_pollTrackMetadataChanged = false;
    client.m_pollTrackIdentityChanged = false;
    client.m_pollSnapshotChanged = false;
    QVERIFY(client.processBinarySnapshot(playingWithCover(track, cover, 6)));
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/Album/cover.jpg#v=6"));
    QVERIFY(client.m_pollTrackMetadataChanged);
    QVERIFY(!client.m_pollTrackIdentityChanged);
    QVERIFY(!client.m_pollSnapshotChanged);
}

void BridgeClientTest::trackCoverHasNoFallbackOfTheUisOwn() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Images the backend's rule does not take, which the UI used to.
    for (const QString &name : {QStringLiteral("cover.webp"), QStringLiteral("albumart.bmp")}) {
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(dir.filePath(name), name.endsWith(QStringLiteral("webp")) ? "PNG" : "BMP"));
    }
    const QString first = dir.filePath(QStringLiteral("01.flac"));
    const QString second = dir.filePath(QStringLiteral("02.flac"));
    const QString cover = dir.filePath(QStringLiteral("front.jpg"));
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(playingWithCover(first, cover, 1)));
    QVERIFY(!client.currentTrackCoverPath().isEmpty());

    // The backend now finds no cover, for this track and the next one of the
    // folder: the UI shows none rather than one it chose or kept itself.
    QVERIFY(client.processBinarySnapshot(playingWithCover(first, QString(), 0)));
    QCOMPARE(client.currentTrackCoverPath(), QString());
    QVERIFY(client.processBinarySnapshot(playingWithCover(second, QString(), 0)));
    QCOMPARE(client.currentTrackCoverPath(), QString());
    QCoreApplication::processEvents();
    QCOMPARE(client.currentTrackCoverPath(), QString());
}

namespace {

// A snapshot of `trackPath` at `token` in `state`, with the metadata the
// backend holds: that of `metadataPath`, whose cover is `coverPath`. A track
// change sends the metadata of the track before until the backend has read
// the new track's.
BinaryBridgeCodec::DecodedSnapshot trackWithMetadataOf(
    const QString &trackPath, quint64 token, const QString &metadataPath,
    const QString &coverPath, int state = 1) {
    BinaryBridgeCodec::DecodedSnapshot snapshot = playingWithCover(metadataPath, coverPath, 1);
    snapshot.playback.state = state;
    snapshot.playback.currentPath = trackPath;
    snapshot.playback.trackToken = token;
    return snapshot;
}

// A snapshot of `trackPath` at `token` with no metadata section.
BinaryBridgeCodec::DecodedSnapshot trackWithoutMetadata(
    const QString &trackPath, quint64 token, int state = 1) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = state;
    snapshot.playback.currentPath = trackPath;
    snapshot.playback.trackToken = token;
    return snapshot;
}

} // namespace

// A track change tells the new path before the new track's metadata: the
// cover shown stays until the metadata tells the new track's, so no frame
// shows the placeholder of a track known to have no cover (#466).
void BridgeClientTest::trackCoverStaysUntilTheNextTracksCoverIsKnown_data() {
    QTest::addColumn<QString>("nextCover");
    QTest::addColumn<int>("state");
    QTest::addColumn<bool>("gapless");
    QTest::newRow("covered to covered") << QStringLiteral("/music/B/cover.jpg") << 1 << false;
    QTest::newRow("covered to none") << QString() << 1 << false;
    // The engine goes on from the end of one track into the next, its clock
    // advancing all through the change.
    QTest::newRow("gapless covered to covered") << QStringLiteral("/music/B/cover.jpg") << 1
                                                << true;
    QTest::newRow("gapless covered to none") << QString() << 1 << true;
    // The next track chosen while stopped.
    QTest::newRow("stopped covered to covered") << QStringLiteral("/music/B/cover.jpg") << 0
                                                << false;
    QTest::newRow("stopped covered to none") << QString() << 0 << false;
}

void BridgeClientTest::trackCoverStaysUntilTheNextTracksCoverIsKnown() {
    QFETCH(QString, nextCover);
    QFETCH(int, state);
    QFETCH(bool, gapless);
    const QString first = QStringLiteral("/music/A/01.flac");
    const QString second = QStringLiteral("/music/B/01.flac");
    const QString firstCover = QStringLiteral("/music/A/cover.jpg");
    const QString firstUrl = QStringLiteral("image://covers//music/A/cover.jpg#v=1");
    // In a gapless change, every snapshot is at a sampled, advancing
    // position: the first track's end, then the next one's start.
    const auto played = [gapless](BinaryBridgeCodec::DecodedSnapshot snapshot, double seconds) {
        if (gapless) {
            snapshot.playback.positionSeconds = seconds;
            snapshot.playback.durationSeconds = 180.0;
            snapshot.playback.positionSampledAtNs = monotonicNowNs();
            snapshot.playback.positionAdvancing = true;
        }
        return snapshot;
    };
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(
        played(trackWithMetadataOf(first, 1, first, firstCover, state), 179.95)));
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);

    // The new path, with the metadata of the track before; then a snapshot
    // without metadata; then the old track's metadata once more.
    QVERIFY(client.processBinarySnapshot(
        played(trackWithMetadataOf(second, 2, first, firstCover, state), 0.01)));
    QCOMPARE(client.currentTrackPath(), second);
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);
    client.processBinarySnapshot(played(trackWithoutMetadata(second, 2, state), 0.03));
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);
    client.processBinarySnapshot(
        played(trackWithMetadataOf(second, 2, first, firstCover, state), 0.05));
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);

    // The new track's metadata tells its cover, or that it has none.
    QVERIFY(client.processBinarySnapshot(
        played(trackWithMetadataOf(second, 2, second, nextCover, state), 0.07)));
    const QString expected = nextCover.isEmpty()
        ? QString()
        : QStringLiteral("image://covers/") + nextCover + QStringLiteral("#v=1");
    QCOMPARE(client.currentTrackCoverPath(), expected);
    // Once known, a snapshot without metadata keeps it.
    client.processBinarySnapshot(played(trackWithoutMetadata(second, 2, state), 0.09));
    QCOMPARE(client.currentTrackCoverPath(), expected);
}

// The next track's first read is dropped for a newer request and read again
// (#519, #525): its metadata comes many snapshots after its path, all of
// which still carry the track before's metadata or none. The cover before
// stays all that while, unchanged, and gives way only when the next track's
// metadata comes: to its cover, or to none.
void BridgeClientTest::trackCoverWaitsForTheNextTracksLateMetadata_data() {
    QTest::addColumn<QString>("nextCover");
    QTest::newRow("covered to covered") << QStringLiteral("/music/B/cover.jpg");
    QTest::newRow("covered to none") << QString();
}

void BridgeClientTest::trackCoverWaitsForTheNextTracksLateMetadata() {
    QFETCH(QString, nextCover);
    const QString first = QStringLiteral("/music/A/01.flac");
    const QString second = QStringLiteral("/music/B/01.flac");
    const QString firstCover = QStringLiteral("/music/A/cover.jpg");
    const QString firstUrl = QStringLiteral("image://covers//music/A/cover.jpg#v=1");
    const auto at = [](BinaryBridgeCodec::DecodedSnapshot snapshot, double seconds) {
        snapshot.playback.positionSeconds = seconds;
        snapshot.playback.durationSeconds = 180.0;
        snapshot.playback.positionSampledAtNs = monotonicNowNs();
        snapshot.playback.positionAdvancing = true;
        return snapshot;
    };
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(
        at(trackWithMetadataOf(first, 1, first, firstCover), 179.9)));
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);

    QVERIFY(client.processBinarySnapshot(
        at(trackWithMetadataOf(second, 2, first, firstCover), 0.01)));
    QCOMPARE(client.currentTrackPath(), second);
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);
    // The heartbeat goes on while the read is dropped and asked for again:
    // the track before's metadata in most snapshots, none in some.
    double seconds = 0.01;
    for (int i = 0; i < 24; ++i) {
        seconds += 0.25;
        client.m_pollTrackMetadataChanged = false;
        BinaryBridgeCodec::DecodedSnapshot heartbeat = i % 3 == 2
            ? trackWithoutMetadata(second, 2)
            : trackWithMetadataOf(second, 2, first, firstCover);
        client.processBinarySnapshot(at(heartbeat, seconds));
        QCOMPARE(client.currentTrackCoverPath(), firstUrl);
        QVERIFY2(!client.m_pollTrackMetadataChanged, qPrintable(QString::number(i)));
    }

    // The next track's metadata, at last.
    client.m_pollTrackMetadataChanged = false;
    QVERIFY(client.processBinarySnapshot(
        at(trackWithMetadataOf(second, 2, second, nextCover), seconds + 0.25)));
    QVERIFY(client.m_pollTrackMetadataChanged);
    const QString expected = nextCover.isEmpty()
        ? QString()
        : QStringLiteral("image://covers/") + nextCover + QStringLiteral("#v=1");
    QCOMPARE(client.currentTrackCoverPath(), expected);
    client.processBinarySnapshot(at(trackWithoutMetadata(second, 2), seconds + 0.5));
    QCOMPARE(client.currentTrackCoverPath(), expected);
}

// Repeat One plays the same file again under a new token: its cover stays
// through the change and the backend's new read of its metadata, whether
// the track has a cover or none.
void BridgeClientTest::trackCoverStaysThroughRepeatOne() {
    const QString track = QStringLiteral("/music/A/01.flac");
    const QString other = QStringLiteral("/music/B/01.flac");
    const QString cover = QStringLiteral("/music/A/cover.jpg");
    const QString coverUrl = QStringLiteral("image://covers//music/A/cover.jpg#v=1");
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.processBinarySnapshot(trackWithMetadataOf(track, 1, track, cover)));
    QCOMPARE(client.currentTrackCoverPath(), coverUrl);
    client.processBinarySnapshot(trackWithoutMetadata(track, 2));
    QCOMPARE(client.currentTrackCoverPath(), coverUrl);
    client.processBinarySnapshot(trackWithMetadataOf(track, 2, track, cover));
    QCOMPARE(client.currentTrackCoverPath(), coverUrl);

    // A track without a cover repeats without the cover of one before.
    QVERIFY(client.processBinarySnapshot(trackWithMetadataOf(other, 3, other, QString())));
    QCOMPARE(client.currentTrackCoverPath(), QString());
    client.processBinarySnapshot(trackWithoutMetadata(other, 4));
    QCOMPARE(client.currentTrackCoverPath(), QString());
    client.processBinarySnapshot(trackWithMetadataOf(other, 4, other, QString()));
    QCOMPARE(client.currentTrackCoverPath(), QString());
}

// The next track's queue row knows its cover before the metadata: that
// cover shows at once. A row without one tells nothing, and the cover shown
// stays until the metadata.
void BridgeClientTest::trackCoverTakesTheQueueRowsCoverBeforeTheMetadata() {
    const QString first = QStringLiteral("/music/A/01.flac");
    const QString second = QStringLiteral("/music/B/01.flac");
    const QString third = QStringLiteral("/music/C/01.flac");
    const QString firstCover = QStringLiteral("/music/A/cover.jpg");
    const QString secondCover = QStringLiteral("/music/B/cover.jpg");
    const QString thirdCover = QStringLiteral("/music/C/cover.jpg");
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot queue = fullQueueSnapshot(1, {first, second, third});
    queue.queue.tracks[0].coverPath = firstCover;
    queue.queue.tracks[1].coverPath = secondCover;
    queue.queue.tracks[1].coverStamp = 7;
    QVERIFY(client.processBinarySnapshot(queue));

    BinaryBridgeCodec::DecodedSnapshot playing = trackWithMetadataOf(first, 1, first, firstCover);
    playing.playback.currentQueueIndex = 0;
    QVERIFY(client.processBinarySnapshot(playing));
    const QString firstUrl = QStringLiteral("image://covers//music/A/cover.jpg#v=1");
    QCOMPARE(client.currentTrackCoverPath(), firstUrl);

    BinaryBridgeCodec::DecodedSnapshot handoff = trackWithMetadataOf(second, 2, first, firstCover);
    handoff.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(handoff));
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/B/cover.jpg#v=7"));
    BinaryBridgeCodec::DecodedSnapshot known = trackWithMetadataOf(second, 2, second, secondCover);
    known.playback.currentQueueIndex = 1;
    known.metadata.coverStamp = 7;
    client.processBinarySnapshot(known);
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/B/cover.jpg#v=7"));

    // The third row has no cover yet: the second's stays until the metadata.
    handoff = trackWithMetadataOf(third, 3, second, secondCover);
    handoff.playback.currentQueueIndex = 2;
    QVERIFY(client.processBinarySnapshot(handoff));
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/B/cover.jpg#v=7"));
    known = trackWithMetadataOf(third, 3, third, thirdCover);
    known.playback.currentQueueIndex = 2;
    QVERIFY(client.processBinarySnapshot(known));
    QCOMPARE(client.currentTrackCoverPath(),
             QStringLiteral("image://covers//music/C/cover.jpg#v=1"));
}

void BridgeClientTest::mprisRepublishesOnTrackChanges_data() {
    QTest::addColumn<bool>("identity");
    QTest::newRow("metadata only") << false;
    QTest::newRow("identity") << true;
}

// MPRIS publishes again when the playing track's tags change, and when
// another track plays.
void BridgeClientTest::mprisRepublishesOnTrackChanges() {
    QFETCH(bool, identity);
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 2;
    client.m_playbackState = QStringLiteral("Playing");
    client.m_currentTrackPath = QStringLiteral("/music/old.flac");
    client.m_playingQueueIndex = 0;
    client.m_currentTrackTitle = QStringLiteral("Old Title");
    client.m_currentTrackArtist = QStringLiteral("Old Artist");

    MprisController controller(&client);
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;

    if (identity) {
        // Change path/index (identity) and emit trackIdentityChanged.
        client.m_currentTrackPath = QStringLiteral("/music/new.flac");
        client.m_playingQueueIndex = 1;
        emit client.trackIdentityChanged();
    } else {
        // Mutate only metadata fields (not path/index).
        client.m_currentTrackTitle = QStringLiteral("New Title");
        client.m_currentTrackArtist = QStringLiteral("New Artist");
        emit client.trackMetadataChanged();
    }

    QVERIFY(controller.m_hasPublishedPlayerState);
    const QVariantMap meta = controller.m_lastPlayerState.metadata;
    if (identity) {
        const QString trackId =
            meta.value(QStringLiteral("mpris:trackid")).value<QDBusObjectPath>().path();
        // Track ID is a D-Bus path derived from the file path hash — verify
        // it's a valid path (not the NoTrack sentinel).
        QVERIFY(!trackId.isEmpty());
        QVERIFY(!trackId.contains(QStringLiteral("NoTrack")));
    } else {
        QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(),
                 QStringLiteral("New Title"));
        const QStringList artists = meta.value(QStringLiteral("xesam:artist")).toStringList();
        QVERIFY(!artists.isEmpty());
        QCOMPARE(artists.first(), QStringLiteral("New Artist"));
    }

    // Clean up D-Bus state before destruction.
    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

// The player names the desktop entry the app runs as, which is the app ID in
// the Flatpak, so that MPRIS clients such as Plasma's media controls find the
// app's name and icon.
void BridgeClientTest::mprisDesktopEntryIsTheAppsDesktopEntry() {
    BridgeClient client;
    isolateBridgeClient(client);
    MprisController controller(&client);
    const QString previous = QGuiApplication::desktopFileName();
    const auto restore = qScopeGuard([&previous]() { QGuiApplication::setDesktopFileName(previous); });

    QGuiApplication::setDesktopFileName(QString());
    QCOMPARE(controller.desktopEntry(), QStringLiteral("ferrous"));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.tiaxi.ferrous"));
    QCOMPARE(controller.desktopEntry(), QStringLiteral("io.github.tiaxi.ferrous"));
}

void BridgeClientTest::mprisPublishesPlaybackStateOnPlaybackSignal() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    client.m_playbackState = QStringLiteral("Stopped");

    MprisController controller(&client);
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;

    emit client.playbackChanged();

    QVERIFY(controller.m_hasPublishedPlayerState);
    QCOMPARE(controller.m_lastPlayerState.playbackStatus, QStringLiteral("Stopped"));
    QCOMPARE(controller.m_lastPlayerState.canPause, false);

    client.m_playbackState = QStringLiteral("Playing");
    emit client.playbackChanged();

    QCOMPARE(controller.m_lastPlayerState.playbackStatus, QStringLiteral("Playing"));
    QCOMPARE(controller.m_lastPlayerState.canPause, true);

    // Reset injected D-Bus state before destruction. The destructor calls
    // unregisterService() when m_serviceRegistered is true, which is a blocking
    // D-Bus roundtrip. In the RPM %check environment this crashes inside libdbus
    // (uninitialised pending-call slot mutex) because no real registration happened.
    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}


void BridgeClientTest::mprisCanPauseWhilePaused() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");

    MprisController controller(&client);

    client.m_playbackState = QStringLiteral("Stopped");
    QCOMPARE(controller.canPause(), false);

    client.m_playbackState = QStringLiteral("Paused");
    QCOMPARE(controller.canPause(), true);

    client.m_playbackState = QStringLiteral("Playing");
    QCOMPARE(controller.canPause(), true);
}

void BridgeClientTest::mprisControllerConstructionDoesNotCrash() {
    // Regression test: constructing MprisController must not crash even when
    // the D-Bus session bus is in the partially-initialised state found in the
    // RPM %check environment (bus is connected but libdbus's global
    // pending-call slot mutex has never been touched in this process).
    //
    // The constructor defers setEnabled() via QTimer::singleShot(0), so the
    // blocking registerService() call only runs when an event loop is spinning.
    // In this test we deliberately do NOT call processEvents() so that the
    // timer never fires — that is the correct test-environment behaviour.
    //
    // The destructor is the other crash site: it called unregisterService()
    // unconditionally when m_serviceRegistered was true. It is now guarded
    // behind isConnected(). In this test m_serviceRegistered stays false
    // (no event loop ran) so the destructor does nothing either way.
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    client.m_playbackState = QStringLiteral("Playing");

    {
        MprisController controller(&client);
        // Construction must not crash. The deferred timer has not fired yet.
        // m_enabled is false until setEnabled() runs, which is intentional.
        QCOMPARE(controller.playbackStatus(), QStringLiteral("Playing"));
        QCOMPARE(controller.canPause(), true);
        // Destructor runs here: must not crash.
    }
}


namespace {

QString publishedArtUrl(const MprisController &controller) {
    return controller.m_lastPlayerState.metadata.value(QStringLiteral("mpris:artUrl")).toString();
}

// Waits for the controller's revision link, and returns the art it publishes.
QString artOnceLinked(MprisController &controller) {
    QSignalSpy ready(&controller.m_artLinks, &CoverRevisionLinks::linkReady);
    if (controller.m_artLinks.pending() && !ready.wait(5000)) {
        return {};
    }
    return publishedArtUrl(controller);
}

bool sentMetadataChange(const QList<QDBusMessage> &signalsSent) {
    return std::any_of(signalsSent.cbegin(), signalsSent.cend(), [](const QDBusMessage &message) {
        return message.member() == QStringLiteral("PropertiesChanged")
            && message.arguments().size() > 1
            && qdbus_cast<QVariantMap>(message.arguments().at(1))
                   .contains(QStringLiteral("Metadata"));
    });
}

} // namespace

void BridgeClientTest::mprisArtUrlConvertsImageProviderToFileUrl() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    client.m_playbackState = QStringLiteral("Playing");
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    // The async image provider URL of a stamped cover, in a folder whose
    // name has a '#'.
    client.m_currentTrackCoverPath =
        CoverImageProvider::urlForPath(QStringLiteral("/music/a#b/cover.jpg"), 12);
    client.m_currentTrackCoverTrackPath = client.m_currentTrackPath;

    MprisController controller(&client);
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;

    emit client.trackMetadataChanged();

    QVERIFY(controller.m_hasPublishedPlayerState);
    // Until the revision's link exists, the cover file itself.
    QCOMPARE(publishedArtUrl(controller), QStringLiteral("file:///music/a%23b/cover.jpg"));
    const QString artUrl = artOnceLinked(controller);
    // Must be a file:// URL, not an image:// URL, and with no query or
    // fragment, which GNOME Shell drops or refuses.
    QVERIFY2(artUrl.startsWith(QStringLiteral("file://")),
             qPrintable(QStringLiteral("Expected file:// URL, got: ") + artUrl));
    const QUrl url(artUrl);
    QVERIFY(!url.hasQuery());
    QVERIFY(!url.hasFragment());
    const QFileInfo link(url.toLocalFile());
    QCOMPARE(link.absolutePath(), CoverRevisionLinks::defaultDirectory());
    QVERIFY(link.isSymLink());
    QCOMPARE(link.symLinkTarget(), QStringLiteral("/music/a#b/cover.jpg"));

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::mprisPublishesNewArtWhenTheCoverIsReplacedAtTheSamePath() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cover = dir.filePath(QStringLiteral("cover.jpg"));
    QFile file(cover);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("first cover");
    file.close();

    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    const QString track = dir.filePath(QStringLiteral("01.flac"));
    QVERIFY(client.processBinarySnapshot(playingWithCover(track, cover, 1)));

    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.trackMetadataChanged();
    const QString firstArt = artOnceLinked(controller);
    QVERIFY(QUrl(firstArt).toLocalFile().startsWith(CoverRevisionLinks::defaultDirectory()));
    signalsSent.clear();

    // The image is replaced at the same path, and the backend gives it stamp 2.
    QVERIFY(client.processBinarySnapshot(playingWithCover(track, cover, 2)));
    emit client.trackMetadataChanged();
    QCOMPARE(publishedArtUrl(controller), firstArt);
    const QString secondArt = artOnceLinked(controller);

    // A path of its own, which GNOME Shell's file comparison sees as new art.
    QVERIFY(QUrl(secondArt).toLocalFile() != QUrl(firstArt).toLocalFile());
    QCOMPARE(QFileInfo(QUrl(secondArt).toLocalFile()).symLinkTarget(), cover);
    QVERIFY2(sentMetadataChange(signalsSent), "the new art is published");
    // The cover itself is left as it was.
    QVERIFY(!QFileInfo(cover).isSymLink());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("first cover"));

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::coverRevisionLinksAreMadeOncePerStampAndOldOnesRemoved() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString linkDir = dir.filePath(QStringLiteral("cache/ferrous/mpris_art"));
    const QString cover = dir.filePath(QStringLiteral("Album/Cover.JPG"));
    QVERIFY(QDir().mkpath(QFileInfo(cover).absolutePath()));
    QFile coverFile(cover);
    QVERIFY(coverFile.open(QIODevice::WriteOnly));
    coverFile.write("cover");
    coverFile.close();

    CoverRevisionLinks links(linkDir);
    QSignalSpy ready(&links, &CoverRevisionLinks::linkReady);
    QSignalSpy failed(&links, &CoverRevisionLinks::linkFailed);
    QStringList made;
    for (quint64 stamp = 1; stamp <= 7; ++stamp) {
        QCOMPARE(links.linkFor(cover, stamp), QString());
        QVERIFY(links.pending());
        QVERIFY(ready.wait(5000));
        const QString link = links.linkFor(cover, stamp);
        QVERIFY(!link.isEmpty());
        QVERIFY(!made.contains(link));
        QCOMPARE(QFileInfo(link).symLinkTarget(), cover);
        QVERIFY(link.endsWith(QStringLiteral("-%1.jpg").arg(stamp)));
        made.append(link);
        if (stamp == 1) {
            // Files Ferrous did not make there stay, whatever their names.
            QFile foreign(QDir(linkDir).filePath(QFileInfo(link).fileName().replace(
                QStringLiteral("-1.jpg"), QStringLiteral("-0.jpg"))));
            QVERIFY(foreign.open(QIODevice::WriteOnly));
            foreign.close();
            QFile notes(QDir(linkDir).filePath(QStringLiteral("notes.txt")));
            QVERIFY(notes.open(QIODevice::WriteOnly));
            notes.close();
        }
    }
    QCOMPARE(failed.count(), 0);

    // The newest links stay, so a consumer reading the previous one finds it.
    const QStringList names = QDir(linkDir).entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
    QStringList expected;
    for (qsizetype index = made.size() - CoverRevisionLinks::kKeptLinks; index < made.size(); ++index) {
        expected.append(QFileInfo(made.at(index)).fileName());
    }
    expected.append(QFileInfo(made.first()).fileName().replace(
        QStringLiteral("-1.jpg"), QStringLiteral("-0.jpg")));
    expected.append(QStringLiteral("notes.txt"));
    expected.sort();
    QCOMPARE(names, expected);
    QVERIFY(QFileInfo(cover).isFile() && !QFileInfo(cover).isSymLink());

    // Asking again for a revision that exists needs no work.
    QCOMPARE(links.linkFor(cover, 7), made.last());
    QVERIFY(!links.pending());
}

void BridgeClientTest::mprisMetadataIsRebuiltOnlyForTrackChanges() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    client.m_playbackState = QStringLiteral("Playing");
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    client.m_currentTrackTitle = QStringLiteral("First");
    client.m_durationSeconds = 100.0;

    MprisController controller(&client);
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.playbackChanged();
    QCOMPARE(controller.m_lastPlayerState.metadata.value(QStringLiteral("xesam:title")).toString(),
             QStringLiteral("First"));
    QCOMPARE(controller.m_lastPlayerState.metadata.value(QStringLiteral("mpris:length")).toLongLong(),
             100000000LL);

    // Playback heartbeats reuse the cached map instead of rebuilding it.
    client.m_currentTrackTitle = QStringLiteral("Unannounced");
    client.playbackClock()->holdAt(12.0);
    emit client.playbackChanged();
    QCOMPARE(controller.metadata().value(QStringLiteral("xesam:title")).toString(),
             QStringLiteral("First"));

    // A new length is still published.
    client.m_durationSeconds = 200.0;
    emit client.playbackChanged();
    QCOMPARE(controller.m_lastPlayerState.metadata.value(QStringLiteral("mpris:length")).toLongLong(),
             200000000LL);

    client.m_currentTrackTitle = QStringLiteral("Second");
    emit client.trackMetadataChanged();
    QCOMPARE(controller.m_lastPlayerState.metadata.value(QStringLiteral("xesam:title")).toString(),
             QStringLiteral("Second"));

    const QString firstTrackId = controller.currentTrackIdPath();
    client.m_currentTrackPath = QStringLiteral("/music/other.flac");
    emit client.trackIdentityChanged();
    QVERIFY(controller.currentTrackIdPath() != firstTrackId);
    QCOMPARE(
        controller.m_lastPlayerState.metadata.value(QStringLiteral("mpris:trackid"))
            .value<QDBusObjectPath>().path(),
        controller.currentTrackIdPath());

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::mprisAlbumArtistComesFromAlbumArtistTag() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_queueLength = 1;
    client.m_currentTrackPath = QStringLiteral("/music/concerto.flac");
    client.m_currentTrackArtist = QStringLiteral("Soloist");
    client.m_currentTrackAlbumArtist = QStringLiteral("Orchestra");

    MprisController controller(&client);
    QVariantMap meta = controller.metadata();
    QCOMPARE(meta.value(QStringLiteral("xesam:artist")).toStringList(), QStringList{QStringLiteral("Soloist")});
    QCOMPARE(meta.value(QStringLiteral("xesam:albumArtist")).toStringList(), QStringList{QStringLiteral("Orchestra")});

    // Without an album artist tag the field is left out, not filled with the track artist.
    client.m_currentTrackAlbumArtist.clear();
    emit client.trackMetadataChanged();
    meta = controller.metadata();
    QVERIFY(!meta.contains(QStringLiteral("xesam:albumArtist")));
    QCOMPARE(meta.value(QStringLiteral("xesam:artist")).toStringList(), QStringList{QStringLiteral("Soloist")});
}

// A file whose tag lacks its title and artist comes with those fields
// empty: the title shows the file's name, and the artist is left out, here
// and over MPRIS, rather than given a stand-in (#560).
void BridgeClientTest::trackWithoutTitleOrArtistTagsShowsItsFileName() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/untitled take.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.album = QStringLiteral("Fixture Album");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("untitled take.flac"));
    QVERIFY(client.currentTrackArtist().isEmpty());
    QCOMPARE(client.currentTrackAlbum(), QStringLiteral("Fixture Album"));

    client.m_queueLength = 1;
    MprisController controller(&client);
    const QVariantMap meta = controller.metadata();
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("untitled take.flac"));
    QVERIFY(!meta.contains(QStringLiteral("xesam:artist")));
    QCOMPARE(meta.value(QStringLiteral("xesam:album")).toString(), QStringLiteral("Fixture Album"));
}

namespace {

// The text a client shows for the playing track, as one set.
QVariantList trackText(const BridgeClient &client) {
    return {client.currentTrackTitle(), client.currentTrackArtist(), client.currentTrackAlbum(),
            client.currentTrackGenre(), client.currentTrackYear(), client.currentTrackNumber(),
            client.currentTrackTotal()};
}

BinaryBridgeCodec::DecodedSnapshot playingTaggedTrack(const QString &path, const QString &name, int year,
                                                      int number) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = path;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = path;
    snapshot.metadata.title = name + QStringLiteral(" Title");
    snapshot.metadata.artist = name + QStringLiteral(" Artist");
    snapshot.metadata.album = name + QStringLiteral(" Album");
    snapshot.metadata.genre = name + QStringLiteral(" Genre");
    snapshot.metadata.year = year;
    snapshot.metadata.trackNumber = number;
    snapshot.metadata.trackTotal = 8;
    return snapshot;
}

} // namespace

// The next tagged track's path comes before its queue row and metadata:
// until its metadata comes, the track before's text stays whole, with no
// file name or blanks in between, then the next track's shows in one step,
// here and over MPRIS (#560).
void BridgeClientTest::nextTrackHoldsTheTextBeforeUntilItsOwnIsKnown() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingTaggedTrack(QStringLiteral("/fixture/a.flac"), QStringLiteral("A"), 2001, 3);
    QVERIFY(client.processBinarySnapshot(snapshot));
    const QVariantList textOfA{QStringLiteral("A Title"), QStringLiteral("A Artist"), QStringLiteral("A Album"),
                               QStringLiteral("A Genre"), 2001, 3, 8};
    QCOMPARE(trackText(client), textOfA);
    client.m_queueLength = 1;
    MprisController controller(&client);

    // B plays, with the metadata still A's, over two snapshots.
    snapshot.playback.currentPath = QStringLiteral("/fixture/b.flac");
    for (int pass = 0; pass < 2; ++pass) {
        client.m_pollTrackMetadataChanged = false;
        snapshot.playback.positionSeconds = pass;
        QVERIFY(client.processBinarySnapshot(snapshot));
        QVERIFY(!client.m_pollTrackMetadataChanged);
        QCOMPARE(trackText(client), textOfA);
    }
    emit client.trackIdentityChanged();
    QCOMPARE(controller.metadata().value(QStringLiteral("xesam:title")).toString(), QStringLiteral("A Title"));

    client.m_pollTrackMetadataChanged = false;
    QVERIFY(client.processBinarySnapshot(
        playingTaggedTrack(QStringLiteral("/fixture/b.flac"), QStringLiteral("B"), 2002, 5)));
    QVERIFY(client.m_pollTrackMetadataChanged);
    const QVariantList textOfB{QStringLiteral("B Title"), QStringLiteral("B Artist"), QStringLiteral("B Album"),
                               QStringLiteral("B Genre"), 2002, 5, 8};
    QCOMPARE(trackText(client), textOfB);
    emit client.trackMetadataChanged();
    const QVariantMap meta = controller.metadata();
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("B Title"));
    QCOMPARE(meta.value(QStringLiteral("xesam:artist")).toStringList(), QStringList{QStringLiteral("B Artist")});

    // Its own metadata that lacks a field leaves it empty, never A's or B's
    // before.
    BinaryBridgeCodec::DecodedSnapshot untitled =
        playingTaggedTrack(QStringLiteral("/fixture/b.flac"), QStringLiteral("B"), 2002, 5);
    untitled.metadata.title.clear();
    untitled.metadata.genre.clear();
    QVERIFY(client.processBinarySnapshot(untitled));
    QCOMPARE(trackText(client), (QVariantList{QStringLiteral("b.flac"), QStringLiteral("B Artist"),
                                              QStringLiteral("B Album"), QString(), 2002, 5, 8}));
}

// After a tagged track, the next one whose tag lacks its title, artist and
// album: the text before stays until its metadata comes, which then leaves
// the file name and no artist or album, here and over MPRIS (#560).
void BridgeClientTest::nextTrackWithoutTagsKeepsNoTextOfTheTrackBefore() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString untaggedPath = QStringLiteral("/fixture/untitled take.flac");
    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingTaggedTrack(QStringLiteral("/fixture/tagged.flac"), QStringLiteral("Tagged"), 2001, 4);
    QVERIFY(client.processBinarySnapshot(snapshot));
    const QVariantList taggedText = trackText(client);
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("Tagged Title"));
    client.m_queueLength = 1;
    MprisController controller(&client);

    // The next track, with no queue row and the metadata still the track before's.
    snapshot.playback.currentPath = untaggedPath;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(trackText(client), taggedText);

    // Its own metadata, which has none of them.
    snapshot.metadata = {};
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = untaggedPath;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(trackText(client), (QVariantList{QStringLiteral("untitled take.flac"), QString(), QString(),
                                              QString(), QVariant(), 0, 0}));
    emit client.trackMetadataChanged();
    const QVariantMap meta = controller.metadata();
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("untitled take.flac"));
    QVERIFY(!meta.contains(QStringLiteral("xesam:artist")));
    QVERIFY(!meta.contains(QStringLiteral("xesam:album")));
}

// A track whose text is not known yet when playback stops on it has no
// text of the track before: it shows its file name (#560).
void BridgeClientTest::stoppingEndsTheWaitForTheTracksText() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingTaggedTrack(QStringLiteral("/fixture/a.flac"), QStringLiteral("A"), 2001, 3);
    QVERIFY(client.processBinarySnapshot(snapshot));
    snapshot.playback.currentPath = QStringLiteral("/fixture/b.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("A Title"));

    snapshot.playback.state = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(trackText(client), (QVariantList{QStringLiteral("b.flac"), QString(), QString(), QString(),
                                              QVariant(), 0, 0}));
}

// Stop, then Clear: the engine keeps the stopped track current, then, its
// queue empty, reports none. The client then has no track, its path and
// text gone with it, so the now-playing card says "Nothing playing" (the
// stopped track's path outlived the queue, and the card kept the track).
void BridgeClientTest::clearingTheQueueWhileStoppedLeavesNoTrack() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingTaggedTrack(QStringLiteral("/fixture/a.flac"), QStringLiteral("A"), 2001, 3);
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("A Title"));

    // Stopped: the track stays current, with its text.
    snapshot.playback.state = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.playbackState(), QStringLiteral("Stopped"));
    QCOMPARE(client.currentTrackPath(), QStringLiteral("/fixture/a.flac"));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("A Title"));
    QCOMPARE(client.currentTrackArtist(), QStringLiteral("A Artist"));

    // The queue cleared: no current track, though the metadata last sent
    // still describes the stopped one.
    snapshot.playback.currentPath.clear();
    snapshot.playback.currentQueueIndex = -1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackPath().isEmpty());
    QCOMPARE(trackText(client), (QVariantList{QString(), QString(), QString(), QString(), QVariant(), 0, 0}));
    QCOMPARE(client.playbackState(), QStringLiteral("Stopped"));
}

// The text falls back to the current track's queue row, never to the row at
// the playing index when that row holds another track (#560).
void BridgeClientTest::trackTextComesFromTheCurrentTracksQueueRowOnly() {
    BridgeClient client;
    isolateBridgeClient(client);
    QueueRowData other;
    other.title = QStringLiteral("Other Title");
    other.artist = QStringLiteral("Other Artist");
    other.album = QStringLiteral("Other Album");
    other.path = QStringLiteral("/fixture/other.flac");
    QueueRowData current;
    current.title = QStringLiteral("untitled take");
    current.album = QStringLiteral("Row Album");
    current.path = QStringLiteral("/fixture/untitled take.flac");
    QVERIFY(client.m_queueRowsModel.setRows({other, current}));
    client.m_queueLength = 2;
    client.m_queuePathFirstIndexStale = true;

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentQueueIndex = 0; // a row that lags the queue
    snapshot.playback.currentPath = current.path;
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = current.path;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("untitled take"));
    QVERIFY(client.currentTrackArtist().isEmpty());
    QCOMPARE(client.currentTrackAlbum(), QStringLiteral("Row Album"));
}

void BridgeClientTest::albumArtistFollowsMatchingMetadataAcrossTracks() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/first.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.artist = QStringLiteral("Soloist");
    snapshot.metadata.albumArtist = QStringLiteral("Orchestra");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackAlbumArtist(), QStringLiteral("Orchestra"));

    // Metadata still describes the previous track: do not carry its album artist over.
    snapshot.playback.currentPath = QStringLiteral("/fixture/next.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackAlbumArtist().isEmpty());

    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.albumArtist = QStringLiteral("Ensemble");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackAlbumArtist(), QStringLiteral("Ensemble"));

    // The decoder reads the album artist between album and genre.
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    auto appendText = [&stream](const QByteArray &value) {
        stream << quint32(value.size());
        stream.writeRawData(value.constData(), value.size());
    };
    for (const QByteArray &text : {QByteArray("/fixture/a.flac"), QByteArray("Title"), QByteArray("Artist"),
                                   QByteArray("Album"), QByteArray("Album Artist"), QByteArray("Genre")}) {
        appendText(text);
    }
    stream << qint32(2001) << quint32(44100) << quint32(0) << quint16(2) << quint16(16);
    appendText("FLAC");
    stream << quint32(0);
    appendText("/fixture/cover.jpg");
    stream << quint64(0x0102030405060708ULL); // cover stamp, after the cover path
    stream << quint32(0);
    QByteArray packet;
    QDataStream header(&packet, QIODevice::WriteOnly);
    header.setByteOrder(QDataStream::LittleEndian);
    header << quint32(0xFE550001u) << quint32(16 + payload.size())
           << quint16(BinaryBridgeCodec::SectionMetadata) << quint16(0)
           << quint32(payload.size());
    packet.append(payload);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.metadata.albumArtist, QStringLiteral("Album Artist"));
    QCOMPARE(decoded.metadata.genre, QStringLiteral("Genre"));
    QCOMPARE(decoded.metadata.year, 2001);
    QCOMPARE(decoded.metadata.coverPath, QStringLiteral("/fixture/cover.jpg"));
    QCOMPARE(decoded.metadata.coverStamp, quint64(0x0102030405060708ULL));
}

void BridgeClientTest::mprisPositionReadsThePlaybackClock() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    client.m_queueLength = 1;
    // The engine read 10 s two seconds ago, and playback went on.
    auto snapshot = playbackSnapshot(QStringLiteral("/music/track.flac"), 10.0, 1);
    snapshot.playback.positionSampledAtNs = monotonicNowNs() - 2'000'000'000LL;
    QVERIFY(client.processBinarySnapshot(snapshot));

    MprisController controller(&client);
    const double position = static_cast<double>(controller.positionUs()) / 1e6;
    QVERIFY2(position >= 12.0 && position < 12.5, qPrintable(QString::number(position)));

    // A relative seek starts from there too.
    controller.seek(5'000'000);
    QVERIFY(client.m_pendingSeek);
    QVERIFY(client.m_pendingSeekTargetSeconds >= 17.0);
    QVERIFY(client.m_pendingSeekTargetSeconds < 17.5);
    QCOMPARE(controller.positionUs(),
             static_cast<qlonglong>(std::llround(client.m_pendingSeekTargetSeconds * 1e6)));
}

void BridgeClientTest::mprisRateWritePausesOnlyForZero() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    client.m_playbackState = QStringLiteral("Playing");
    MprisController controller(&client);
    // The isolated client reports every command it tries to send as a bridge error.
    QSignalSpy sentCommands(&client, &BridgeClient::bridgeError);

    controller.setRate(1.5);
    controller.setRate(1.0);
    QCOMPARE(sentCommands.count(), 0);
    QCOMPARE(controller.rate(), 1.0);

    controller.setRate(0.0);
    QCOMPARE(sentCommands.count(), 1);
    QCOMPARE(controller.rate(), 1.0);

    // The D-Bus player interface exposes Rate as writable and has OpenUri.
    const QMetaObject *playerMeta = nullptr;
    for (const QDBusAbstractAdaptor *adaptor : controller.findChildren<QDBusAbstractAdaptor *>()) {
        const QMetaObject *meta = adaptor->metaObject();
        const int info = meta->indexOfClassInfo("D-Bus Interface");
        if (info >= 0 && QByteArray(meta->classInfo(info).value()) == "org.mpris.MediaPlayer2.Player") {
            playerMeta = meta;
        }
    }
    QVERIFY(playerMeta != nullptr);
    QVERIFY(playerMeta->property(playerMeta->indexOfProperty("Rate")).isWritable());
    QVERIFY(playerMeta->indexOfSlot("OpenUri(QString)") >= 0);
}

void BridgeClientTest::mprisOpenUriOpensOnlyLocalFiles() {
    QCOMPARE(MprisController::localPathForOpenUri(QStringLiteral("file:///music/A%20Song.flac")),
             QStringLiteral("/music/A Song.flac"));
    QCOMPARE(MprisController::localPathForOpenUri(QStringLiteral("  file:///music/album/  ")),
             QStringLiteral("/music/album/"));
    const auto key = TrackPath::fromBytes("/music/song\xff.flac");
    QCOMPARE(key, QStringLiteral("file:///music/song%FF.flac"));
    QCOMPARE(MprisController::localPathForOpenUri(TrackPath::fileUrl(key)), key);
    QCOMPARE(MprisController::localPathForOpenUri(QStringLiteral("file:///music/song%25FF.flac")),
             QStringLiteral("/music/song%FF.flac"));
    QVERIFY(MprisController::localPathForOpenUri(QStringLiteral("https://example.com/a.mp3")).isEmpty());
    QVERIFY(MprisController::localPathForOpenUri(QStringLiteral("/music/plain-path.flac")).isEmpty());
    QVERIFY(MprisController::localPathForOpenUri(QStringLiteral("file:")).isEmpty());

    BridgeClient client;
    isolateBridgeClient(client);
    MprisController controller(&client);
    QSignalSpy sentCommands(&client, &BridgeClient::bridgeError);
    QVERIFY(!controller.openUri(QStringLiteral("https://example.com/a.mp3")));
    QCOMPARE(sentCommands.count(), 0);
    QVERIFY(controller.openUri(QStringLiteral("file:///music/track.flac")));
    QCOMPARE(sentCommands.count(), 1);
}

void BridgeClientTest::spectrogramModesReachTheViewsBeforeTheBackend_data() {
    QTest::addColumn<QByteArray>("mode");
    QTest::newRow("display") << QByteArray("spectrogramDisplayMode");
    QTest::newRow("channels") << QByteArray("spectrogramViewMode");
}

void BridgeClientTest::spectrogramModesReachTheViewsBeforeTheBackend() {
    // The backend's worker answers a display-mode request with columns for
    // the new mode, which go to the views straight from the bridge: the
    // views have the mode before the request leaves (#586).
    BridgeClient client;
    isolateBridgeClient(client);
    QFETCH(QByteArray, mode);
    const QMetaObject *meta = client.metaObject();
    const QMetaProperty property = meta->property(meta->indexOfProperty(mode.constData()));
    QVERIFY(property.hasNotifySignal());
    QSignalSpy announced(&client, property.notifySignal());
    QList<int> announcedAtSend;
    client.m_sendCommandOverride = [&announced, &announcedAtSend](const QByteArray &) {
        announcedAtSend.push_back(static_cast<int>(announced.count()));
        return true;
    };
    const auto setMode = [&](int value) {
        if (mode == "spectrogramViewMode") {
            client.setSpectrogramViewMode(value);
        } else {
            client.setSpectrogramDisplayMode(value);
        }
    };
    setMode(1);
    setMode(0);
    QCOMPARE(announcedAtSend, (QList<int>{1, 2}));
    QCOMPARE(property.read(&client).toInt(), 0);

    // The backend's changes come with the snapshot notification, so a
    // snapshot from before the request, which the next one corrects,
    // announces nothing.
    QSignalSpy snapshots(&client, &BridgeClient::snapshotChanged);
    const auto applySnapshot = [&client](int value) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.settings.present = true;
        snapshot.settings.spectrogramDisplayMode = value;
        snapshot.settings.spectrogramViewMode = value;
        client.resetPollChanges();
        QVERIFY(client.processBinarySnapshot(snapshot));
        client.schedulePollChanges();
    };
    applySnapshot(1);
    applySnapshot(0);
    QTRY_VERIFY(snapshots.count() > 0);
    QCOMPARE(announced.count(), 2);
    applySnapshot(1);
    QCOMPARE(announced.count(), 2);
    QTRY_COMPARE(announced.count(), 3);
    QCOMPARE(property.read(&client).toInt(), 1);
}

void BridgeClientTest::eventsAreLoggedAsInfoLinesAndCopiedWithoutPaths() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.push_back(payload);
        return true;
    };
    const QString root = QStringLiteral("/srv/fixture-music");
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    BinaryBridgeCodec::DecodedLibraryRoot entry;
    entry.path = root;
    snapshot.library.rootEntries = {entry};
    snapshot.library.rootPaths = {root};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.libraryRoots(), QStringList{root});

    const QString song =
        root + QStringLiteral("/Fixture Artist/Fixture Album \"Deluxe\" (1999)/01 Fixture Song.flac");
    client.logInfo(QStringLiteral("library"), QStringLiteral("Scanning %1.").arg(DiagnosticsLog::quotedPath(song)));
    MprisController controller(&client);
    controller.next();
    controller.setShuffle(true);
    const auto uri = [](const QString &path) { return QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded); };
    QVERIFY(controller.openUri(uri(root + QStringLiteral("/Other/02 Other Song.ogg"))));
    QVERIFY(controller.openUri(uri(QStringLiteral("/media/stick/03 Loose Song.mp3"))));
    client.reportError(BinaryBridgeCodec::ErrorCategoryPlayback, QStringLiteral("Could not play the file."),
                       song, BinaryBridgeCodec::ErrorSeverityWarning);
    client.logDebug(QStringLiteral("app"), QStringLiteral("only with FERROUS_LOG=debug"));
    client.reloadDiagnosticsFromDisk();
    QTRY_VERIFY(!client.diagnosticsLoading());

    const QStringList lines = client.diagnosticsText().split(QLatin1Char('\n'));
    const auto lineEnding = [&lines](const QString &tail) {
        return std::any_of(lines.begin(), lines.end(), [&tail](const QString &line) {
            return line.startsWith(QLatin1Char('[')) && line.endsWith(tail);
        });
    };
    QVERIFY2(lineEnding(QStringLiteral("] [library] info: Scanning %1.").arg(DiagnosticsLog::quotedPath(song))),
             qPrintable(client.diagnosticsText()));
    QVERIFY(lineEnding(QStringLiteral("] [mpris] info: Next.")));
    QVERIFY(lineEnding(QStringLiteral("] [mpris] info: Shuffle set on.")));
    QVERIFY(!client.diagnosticsText().contains(QStringLiteral("only with FERROUS_LOG=debug")));

    // The copy keeps the events and drops every path and file name.
    const QString copied = client.diagnosticsTextWithoutPaths();
    QCOMPARE(copied.count(QLatin1Char('\n')), client.diagnosticsText().count(QLatin1Char('\n')));
    for (const QString &leak : {root, QStringLiteral("Fixture Artist"), QStringLiteral("Fixture Album"),
                                QStringLiteral("Fixture Song"), QStringLiteral("Other Song"),
                                QStringLiteral("Loose Song"), QStringLiteral("/media/stick"),
                                QStringLiteral("Deluxe")}) {
        QVERIFY2(!copied.contains(leak), qPrintable(leak + QStringLiteral(" in:\n") + copied));
    }
    QVERIFY2(copied.contains(QStringLiteral("[library] info: Scanning \"<library 1>/\u2026.flac\".")),
             qPrintable(copied));
    QVERIFY(copied.contains(QStringLiteral("[mpris] info: OpenUri \"<library 1>/\u2026.ogg\".")));
    QVERIFY(copied.contains(QStringLiteral("[mpris] info: OpenUri \"<path>.mp3\".")));
    QVERIFY(copied.contains(QStringLiteral("[playback] warning: Could not play the file. (<library 1>/\u2026.flac)")));
    QVERIFY(copied.contains(QStringLiteral("[mpris] info: Next.")));

    client.copyDiagnosticsWithoutPaths();
    QCOMPARE(QGuiApplication::clipboard()->text(), copied);
}

namespace {
// The positions of the MPRIS Seeked signals among `messages`.
QList<qlonglong> seekedPositions(const QList<QDBusMessage> &messages) {
    QList<qlonglong> positions;
    for (const QDBusMessage &message : messages) {
        if (message.member() == QStringLiteral("Seeked")) {
            positions.append(message.arguments().value(0).toLongLong());
        }
    }
    return positions;
}

BinaryBridgeCodec::DecodedSnapshot playingSnapshot(const QString &path, double position) {
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = path;
    snapshot.playback.positionSeconds = position;
    snapshot.playback.durationSeconds = 180.0;
    return snapshot;
}
} // namespace

void BridgeClientTest::mprisSeekedReportsEachSeekWhereItLanded() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_sendCommandOverride = [](const QByteArray &) { return true; };
    const QString path = QStringLiteral("/music/track.flac");
    QVERIFY(client.processBinarySnapshot(playingSnapshot(path, 10.0)));

    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.playbackChanged();
    QVERIFY(controller.m_hasPublishedPlayerState);

    // A seek of 0.2 s, too small to tell from playback by position.
    client.seek(10.2);
    emit client.playbackChanged();
    QVERIFY(seekedPositions(signalsSent).isEmpty());
    auto landed = playingSnapshot(path, 10.2);
    landed.playback.seekSerial = 1;
    landed.playback.seekLandedSerial = 1;
    client.processBinarySnapshot(landed);
    QCOMPARE(seekedPositions(signalsSent), QList<qlonglong>{10200000});

    // A burst: the first seek landed before the second was handled.
    client.seek(40.0);
    client.seek(70.0);
    auto stale = playingSnapshot(path, 40.0);
    stale.playback.seekSerial = 2;
    stale.playback.seekLandedSerial = 2;
    client.processBinarySnapshot(stale);
    QCOMPARE(seekedPositions(signalsSent).size(), 1);
    QCOMPARE(clockPosition(client), 70.0);
    auto last = playingSnapshot(path, 70.0);
    last.playback.seekSerial = 3;
    last.playback.seekLandedSerial = 3;
    client.processBinarySnapshot(last);
    QCOMPARE(seekedPositions(signalsSent), (QList<qlonglong>{10200000, 70000000}));

    // Playback that only moves on reports no seek.
    auto later = playingSnapshot(path, 75.0);
    later.playback.seekSerial = 3;
    later.playback.seekLandedSerial = 3;
    QVERIFY(client.processBinarySnapshot(later));
    emit client.playbackChanged();
    QCOMPARE(seekedPositions(signalsSent).size(), 2);

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::mprisCannotSeekAStoppedTrack() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.append(payload);
        return true;
    };
    client.m_queueLength = 1;
    client.m_currentTrackPath = QStringLiteral("/music/track.flac");
    client.m_durationSeconds = 180.0;
    client.m_playbackState = QStringLiteral("Stopped");

    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.playbackChanged();
    QVERIFY(!controller.canSeek());
    QVERIFY(!controller.m_lastPlayerState.canSeek);

    controller.seek(5000000);
    controller.setPosition(controller.currentTrackIdPath(), 5000000);
    QVERIFY(sent.isEmpty());
    QCOMPARE(clockPosition(client), 0.0);

    // Playing, it can seek, and clients are told.
    signalsSent.clear();
    client.m_playbackState = QStringLiteral("Playing");
    emit client.playbackChanged();
    QVERIFY(controller.canSeek());
    bool announced = false;
    for (const QDBusMessage &message : std::as_const(signalsSent)) {
        const QVariantMap changed = message.arguments().value(1).toMap();
        announced |= message.member() == QStringLiteral("PropertiesChanged")
            && changed.value(QStringLiteral("CanSeek")).toBool();
    }
    QVERIFY(announced);
    controller.seek(5000000);
    QCOMPARE(sent.size(), 1);

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::mprisReportsAReplayOfTheSameFileAsSeeked() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString path = QStringLiteral("/music/track.flac");
    auto snapshot = playingSnapshot(path, 179.5);
    snapshot.playback.trackToken = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));

    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.playbackChanged();

    // Repeat-One plays the file again: same track ID, position from 0.
    snapshot = playingSnapshot(path, 0.05);
    snapshot.playback.trackToken = 2;
    QVERIFY(client.processBinarySnapshot(snapshot));
    emit client.trackIdentityChanged();
    QCOMPARE(seekedPositions(signalsSent), QList<qlonglong>{50000});

    // Another file is a track change, not a seek.
    snapshot = playingSnapshot(QStringLiteral("/music/other.flac"), 0.0);
    snapshot.playback.trackToken = 3;
    QVERIFY(client.processBinarySnapshot(snapshot));
    emit client.trackIdentityChanged();
    QCOMPARE(seekedPositions(signalsSent).size(), 1);

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

namespace {

// A track as MPRIS should export it: its ID, URL, length, text and art
// together.
struct ExportedTrack {
    QString path;
    QString title;
    QString artist;
    QString album;
    qlonglong lengthUs{0};
    QString albumArtist;
    QString artUrl;
};

// What is wrong with `meta` as the metadata of one of `tracks`, or nothing
// when it is one track's whole: an ID with another track's URL, length,
// text, album artist or art is a mix of two tracks. The album artist and the
// art may be left out while they are not known.
QString incoherence(const QVariantMap &meta, const QList<ExportedTrack> &tracks) {
    const QString trackId = meta.value(QStringLiteral("mpris:trackid")).value<QDBusObjectPath>().path();
    for (const ExportedTrack &track : tracks) {
        if (MprisController::trackIdPathFor(track.path) != trackId) {
            continue;
        }
        QStringList wrong;
        if (meta.value(QStringLiteral("xesam:url")).toString()
            != QUrl::fromLocalFile(track.path).toString(QUrl::FullyEncoded)) {
            wrong.append(QStringLiteral("url"));
        }
        if (meta.value(QStringLiteral("xesam:title")).toString() != track.title) {
            wrong.append(QStringLiteral("title"));
        }
        const QStringList artists = track.artist.isEmpty() ? QStringList{} : QStringList{track.artist};
        if (meta.value(QStringLiteral("xesam:artist")).toStringList() != artists) {
            wrong.append(QStringLiteral("artist"));
        }
        if (meta.value(QStringLiteral("xesam:album")).toString() != track.album) {
            wrong.append(QStringLiteral("album"));
        }
        if (meta.value(QStringLiteral("mpris:length")).toLongLong() != track.lengthUs) {
            wrong.append(QStringLiteral("length"));
        }
        if (meta.contains(QStringLiteral("xesam:albumArtist"))
            && meta.value(QStringLiteral("xesam:albumArtist")).toStringList()
                != QStringList{track.albumArtist}) {
            wrong.append(QStringLiteral("album artist"));
        }
        if (meta.contains(QStringLiteral("mpris:artUrl"))
            && meta.value(QStringLiteral("mpris:artUrl")).toString() != track.artUrl) {
            wrong.append(QStringLiteral("art"));
        }
        return wrong.isEmpty() ? QString{}
                               : QStringLiteral("%1 with another track's %2").arg(track.path, wrong.join(u','));
    }
    return QStringLiteral("unknown track ID %1").arg(trackId);
}

// The Metadata values of the PropertiesChanged signals among `messages`.
QList<QVariantMap> publishedMetadata(const QList<QDBusMessage> &messages) {
    QList<QVariantMap> out;
    for (const QDBusMessage &message : messages) {
        if (message.member() != QStringLiteral("PropertiesChanged") || message.arguments().size() < 2) {
            continue;
        }
        const QVariantMap changed = qdbus_cast<QVariantMap>(message.arguments().at(1));
        if (changed.contains(QStringLiteral("Metadata"))) {
            out.append(qdbus_cast<QVariantMap>(changed.value(QStringLiteral("Metadata"))));
        }
    }
    return out;
}

QString trackIdOf(const QVariantMap &meta) {
    return meta.value(QStringLiteral("mpris:trackid")).value<QDBusObjectPath>().path();
}

// The art of the tagged track `name` in playingWithMetadataOf().
QString artOf(const QString &name) {
    return QStringLiteral("file:///fixture/%1-cover.jpg").arg(name);
}

// A tagged track playing as play `token`, `durationSeconds` long, with its
// metadata, or with `metadataOf`'s, which the bridge still has.
BinaryBridgeCodec::DecodedSnapshot playingWithMetadataOf(const QString &path, const QString &metadataOf,
                                                         const QString &name, quint64 token,
                                                         double durationSeconds, double position) {
    BinaryBridgeCodec::DecodedSnapshot snapshot = playingTaggedTrack(metadataOf, name, 2001, 1);
    snapshot.metadata.albumArtist = name + QStringLiteral(" Album Artist");
    snapshot.metadata.coverPath = artOf(name);
    snapshot.playback.currentPath = path;
    snapshot.playback.trackToken = token;
    snapshot.playback.durationSeconds = durationSeconds;
    snapshot.playback.positionSeconds = position;
    return snapshot;
}

bool closeTo(qlonglong left, qlonglong right) {
    return std::abs(left - right) < 50000;
}

} // namespace

// While the bridge holds the text of the track before (#563), MPRIS exports
// that track whole: its ID, URL, length and text. Once the playing track's
// text is known, it exports the playing one whole, in one change, and never
// one track's ID with another's text (#565).
void BridgeClientTest::mprisExportsTheTrackBeforeWholeWhileTheTextIsHeld() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    const QList<ExportedTrack> tracks{
        {pathA, QStringLiteral("A Title"), QStringLiteral("A Artist"), QStringLiteral("A Album"), 100000000,
         QStringLiteral("A Album Artist"), artOf(QStringLiteral("A"))},
        {pathB, QStringLiteral("B Title"), QStringLiteral("B Artist"), QStringLiteral("B Album"), 200000000,
         QStringLiteral("B Album Artist"), artOf(QStringLiteral("B"))},
    };
    QVERIFY(client.processBinarySnapshot(playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9)));
    client.m_queueLength = 2;

    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.trackMetadataChanged();
    const QVariantMap metadataOfA = controller.metadata();
    QCOMPARE(incoherence(metadataOfA, tracks), QString());
    QCOMPARE(trackIdOf(metadataOfA), MprisController::trackIdPathFor(pathA));
    signalsSent.clear();

    // B plays, 200 s long, while the bridge still has A's metadata: the
    // window keeps A's text, and MPRIS A's whole metadata, through the
    // heartbeats and B's length.
    for (int pass = 0; pass < 3; ++pass) {
        QVERIFY(client.processBinarySnapshot(
            playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 200.0, 0.1 * pass)));
        QCOMPARE(client.currentTrackTextPath(), pathA);
        QCOMPARE(client.currentTrackTitle(), QStringLiteral("A Title"));
        if (pass == 0) {
            emit client.trackIdentityChanged();
        }
        emit client.playbackChanged();
        QCOMPARE(controller.metadata(), metadataOfA);
    }
    QVERIFY(publishedMetadata(signalsSent).isEmpty());
    // A's position starts over as B starts under A's ID, which clients are
    // told.
    QCOMPARE(seekedPositions(signalsSent).size(), 1);
    QVERIFY(closeTo(seekedPositions(signalsSent).first(), 0));
    // Position and CanSeek are the playing track's.
    QVERIFY(controller.canSeek());
    QVERIFY(closeTo(controller.positionUs(), 200000));
    signalsSent.clear();

    // B's own metadata: everything changes at once, to B's whole.
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathB, pathB, QStringLiteral("B"), 2, 200.0, 0.5)));
    QCOMPARE(client.currentTrackTextPath(), pathB);
    QVERIFY(client.m_pollTrackMetadataChanged);
    emit client.trackMetadataChanged();
    emit client.playbackChanged();
    const QList<QVariantMap> published = publishedMetadata(signalsSent);
    QCOMPARE(published.size(), 1);
    QCOMPARE(incoherence(published.first(), tracks), QString());
    QCOMPARE(trackIdOf(published.first()), MprisController::trackIdPathFor(pathB));
    QCOMPARE(controller.metadata(), published.first());
    // B started before its ID was exported, so clients are told where it is.
    QCOMPARE(seekedPositions(signalsSent).size(), 1);
    QVERIFY(closeTo(seekedPositions(signalsSent).first(), 500000));

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

// SetPosition during the hold seeks the playing track, whether a client
// names the exported ID, the track before's, or the playing track's own;
// another track's ID is stale (#565).
void BridgeClientTest::mprisSetPositionDuringTheHoldSeeksThePlayingTrack() {
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> sent;
    client.m_sendCommandOverride = [&sent](const QByteArray &payload) {
        sent.append(payload);
        return true;
    };
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    QVERIFY(client.processBinarySnapshot(playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9)));
    client.m_queueLength = 2;
    MprisController controller(&client);
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 200.0, 1.0)));
    emit client.trackIdentityChanged();
    const QString exportedId = trackIdOf(controller.metadata());
    QCOMPARE(exportedId, MprisController::trackIdPathFor(pathA));

    controller.setPosition(MprisController::trackIdPathFor(QStringLiteral("/fixture/other.flac")), 5000000);
    QVERIFY(sent.isEmpty());

    // B is 200 s long, so a position past A's 100 s is B's to take.
    controller.setPosition(exportedId, 150000000);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(clockPosition(client), 150.0);

    controller.setPosition(MprisController::trackIdPathFor(pathB), 20000000);
    QCOMPARE(sent.size(), 2);
    QCOMPARE(clockPosition(client), 20.0);

    // Seek is relative to the playing track's position.
    controller.seek(5000000);
    QCOMPARE(sent.size(), 3);
    QCOMPARE(clockPosition(client), 25.0);
}

// A second track change during the hold keeps the first track's metadata,
// and the export moves on to the track whose text comes, never to the one
// skipped. A stop ends the hold, as it does in the bridge, and so does a
// track whose tags have nothing (#565).
void BridgeClientTest::mprisHoldFollowsASecondTrackChangeAndEndsOnStop() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    const QString pathC = QStringLiteral("/fixture/c.flac");
    const QString pathD = QStringLiteral("/fixture/untitled take.flac");
    const QString pathE = QStringLiteral("/fixture/e.flac");
    const QList<ExportedTrack> tracks{
        {pathA, QStringLiteral("A Title"), QStringLiteral("A Artist"), QStringLiteral("A Album"), 100000000,
         QStringLiteral("A Album Artist"), artOf(QStringLiteral("A"))},
        {pathC, QStringLiteral("C Title"), QStringLiteral("C Artist"), QStringLiteral("C Album"), 300000000,
         QStringLiteral("C Album Artist"), artOf(QStringLiteral("C"))},
        {pathD, QStringLiteral("untitled take.flac"), QString(), QString(), 400000000, QString(), QString()},
        {pathE, QStringLiteral("e.flac"), QString(), QString(), 500000000, QString(), QString()},
    };
    QVERIFY(client.processBinarySnapshot(playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9)));
    client.m_queueLength = 4;
    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.trackMetadataChanged();
    const QVariantMap metadataOfA = controller.metadata();

    // B, then C, before either's text is known.
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 200.0, 0.0)));
    emit client.trackIdentityChanged();
    QCOMPARE(controller.metadata(), metadataOfA);
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathC, pathA, QStringLiteral("A"), 3, 300.0, 0.0)));
    emit client.trackIdentityChanged();
    QCOMPARE(controller.metadata(), metadataOfA);
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathC, pathC, QStringLiteral("C"), 3, 300.0, 0.2)));
    emit client.trackMetadataChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathC));

    // D, whose tags have nothing: its metadata ends the hold, and it is
    // exported with its file name.
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathD, pathC, QStringLiteral("C"), 4, 400.0, 0.0)));
    emit client.trackIdentityChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathC));
    BinaryBridgeCodec::DecodedSnapshot untagged =
        playingWithMetadataOf(pathD, pathD, QStringLiteral("D"), 4, 400.0, 0.1);
    untagged.metadata = {};
    untagged.metadata.present = true;
    untagged.metadata.sourcePath = pathD;
    QVERIFY(client.processBinarySnapshot(untagged));
    emit client.trackMetadataChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathD));

    // E, stopped on before its text is known: the stop ends the hold.
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathE, pathD, QStringLiteral("D"), 5, 500.0, 0.0)));
    emit client.trackIdentityChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathD));
    BinaryBridgeCodec::DecodedSnapshot stopped =
        playingWithMetadataOf(pathE, pathD, QStringLiteral("D"), 5, 500.0, 0.0);
    stopped.playback.state = 0;
    stopped.metadata = untagged.metadata;
    QVERIFY(client.processBinarySnapshot(stopped));
    emit client.playbackChanged();
    emit client.trackMetadataChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathE));

    // No published metadata ever named B, or mixed two tracks.
    const QList<QVariantMap> published = publishedMetadata(signalsSent);
    QCOMPARE(published.size(), 4);
    for (const QVariantMap &meta : published) {
        QCOMPARE(incoherence(meta, tracks), QString());
    }
    // Each start under the exported ID of the track before, and each export
    // of a track that had started, is a seek; the stop is not.
    const QList<qlonglong> seeked = seekedPositions(signalsSent);
    QCOMPARE(seeked.size(), 6);
    QVERIFY(closeTo(seeked.at(2), 200000));
    QVERIFY(closeTo(seeked.at(4), 100000));

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

// The next track whose text reads the same as the track before's: the text
// now describes it, which is a change, and MPRIS exports its ID (#565).
void BridgeClientTest::mprisHoldEndsForATrackWhoseTextReadsTheSame() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    QVERIFY(client.processBinarySnapshot(playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9)));
    client.m_queueLength = 2;
    MprisController controller(&client);
    QVERIFY(client.processBinarySnapshot(
        playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 100.0, 0.0)));
    emit client.trackIdentityChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathA));

    // B's own metadata, the same tags as A's.
    BinaryBridgeCodec::DecodedSnapshot sameText =
        playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 100.0, 0.1);
    sameText.metadata.sourcePath = pathB;
    client.m_pollTrackMetadataChanged = false;
    QVERIFY(client.processBinarySnapshot(sameText));
    QCOMPARE(client.currentTrackTitle(), QStringLiteral("A Title"));
    QCOMPARE(client.currentTrackTextPath(), pathB);
    QVERIFY(client.m_pollTrackMetadataChanged);
    emit client.trackMetadataChanged();
    const QVariantMap meta = controller.metadata();
    QCOMPARE(trackIdOf(meta), MprisController::trackIdPathFor(pathB));
    QCOMPARE(meta.value(QStringLiteral("xesam:url")).toString(),
             QUrl::fromLocalFile(pathB).toString(QUrl::FullyEncoded));
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("A Title"));
}

// B's queue row comes before its metadata and gives no cover: the row ends
// the hold of the text, while the bridge keeps A's cover until B's own is
// known. MPRIS exports B then with no art, rather than A's, and B's art and
// album artist once its metadata tells them (#565).
void BridgeClientTest::mprisExportsNoArtOfTheTrackBeforeAfterTheRowEndsTheHold() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    const QList<ExportedTrack> tracks{
        {pathA, QStringLiteral("A Title"), QStringLiteral("A Artist"), QStringLiteral("A Album"), 100000000,
         QStringLiteral("A Album Artist"), artOf(QStringLiteral("A"))},
        {pathB, QStringLiteral("B Title"), QStringLiteral("B Artist"), QStringLiteral("B Album"), 200000000,
         QStringLiteral("B Album Artist"), artOf(QStringLiteral("B"))},
    };
    QueueRowData rowA;
    rowA.path = pathA;
    rowA.title = QStringLiteral("A Title");
    QueueRowData rowB;
    rowB.path = pathB;
    rowB.title = QStringLiteral("B Title");
    rowB.artist = QStringLiteral("B Artist");
    rowB.album = QStringLiteral("B Album");
    QVERIFY(client.m_queueRowsModel.setRows({rowA, rowB}));
    client.m_queueLength = 2;
    client.m_queuePathFirstIndexStale = true;

    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9);
    snapshot.playback.currentQueueIndex = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.trackMetadataChanged();
    QCOMPARE(controller.metadata().value(QStringLiteral("mpris:artUrl")).toString(), artOf(QStringLiteral("A")));

    // B, with its row and A's metadata.
    snapshot = playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 200.0, 0.0);
    snapshot.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTextPath(), pathB);
    QCOMPARE(client.currentTrackCoverPath(), artOf(QStringLiteral("A")));
    QCOMPARE(client.currentTrackCoverTrackPath(), pathA);
    // As the interface reads them, for the cover's accessible name.
    QCOMPARE(client.property("currentTrackTextPath").toString(), pathB);
    QCOMPARE(client.property("currentTrackCoverTrackPath").toString(), pathA);
    emit client.trackIdentityChanged();
    emit client.trackMetadataChanged();
    QVariantMap meta = controller.metadata();
    QCOMPARE(trackIdOf(meta), MprisController::trackIdPathFor(pathB));
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("B Title"));
    QVERIFY(!meta.contains(QStringLiteral("mpris:artUrl")));
    QVERIFY(!meta.contains(QStringLiteral("xesam:albumArtist")));

    // B's own metadata.
    snapshot = playingWithMetadataOf(pathB, pathB, QStringLiteral("B"), 2, 200.0, 0.2);
    snapshot.playback.currentQueueIndex = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackCoverTrackPath(), pathB);
    emit client.trackMetadataChanged();
    meta = controller.metadata();
    QCOMPARE(meta.value(QStringLiteral("mpris:artUrl")).toString(), artOf(QStringLiteral("B")));
    QCOMPARE(meta.value(QStringLiteral("xesam:albumArtist")).toStringList(),
             QStringList{QStringLiteral("B Album Artist")});

    const QList<QVariantMap> published = publishedMetadata(signalsSent);
    QCOMPARE(published.size(), 3);
    for (const QVariantMap &each : published) {
        QCOMPARE(incoherence(each, tracks), QString());
    }

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

// A stop during the hold ends it with B's file name, while the bridge keeps
// A's cover: MPRIS exports B with no art and no album artist of A's (#565).
void BridgeClientTest::mprisExportsNoArtOfTheTrackBeforeAfterAStopEndsTheHold() {
    BridgeClient client;
    isolateBridgeClient(client);
    const QString pathA = QStringLiteral("/fixture/a.flac");
    const QString pathB = QStringLiteral("/fixture/b.flac");
    const QList<ExportedTrack> tracks{
        {pathA, QStringLiteral("A Title"), QStringLiteral("A Artist"), QStringLiteral("A Album"), 100000000,
         QStringLiteral("A Album Artist"), artOf(QStringLiteral("A"))},
        {pathB, QStringLiteral("b.flac"), QString(), QString(), 200000000, QString(), artOf(QStringLiteral("B"))},
    };
    QVERIFY(client.processBinarySnapshot(playingWithMetadataOf(pathA, pathA, QStringLiteral("A"), 1, 100.0, 99.9)));
    client.m_queueLength = 2;
    MprisController controller(&client);
    QList<QDBusMessage> signalsSent;
    controller.m_signalSink = [&signalsSent](const QDBusMessage &message) {
        signalsSent.append(message);
    };
    controller.m_serviceRegistered = true;
    controller.m_hasPublishedPlayerState = false;
    emit client.trackMetadataChanged();

    BinaryBridgeCodec::DecodedSnapshot snapshot =
        playingWithMetadataOf(pathB, pathA, QStringLiteral("A"), 2, 200.0, 0.0);
    QVERIFY(client.processBinarySnapshot(snapshot));
    emit client.trackIdentityChanged();
    QCOMPARE(trackIdOf(controller.metadata()), MprisController::trackIdPathFor(pathA));
    QCOMPARE(controller.metadata().value(QStringLiteral("mpris:artUrl")).toString(), artOf(QStringLiteral("A")));

    snapshot.playback.state = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTextPath(), pathB);
    QCOMPARE(client.currentTrackCoverTrackPath(), pathA);
    emit client.playbackChanged();
    emit client.trackMetadataChanged();
    const QVariantMap meta = controller.metadata();
    QCOMPARE(trackIdOf(meta), MprisController::trackIdPathFor(pathB));
    QCOMPARE(meta.value(QStringLiteral("xesam:title")).toString(), QStringLiteral("b.flac"));
    QVERIFY(!meta.contains(QStringLiteral("mpris:artUrl")));
    QVERIFY(!meta.contains(QStringLiteral("xesam:albumArtist")));

    const QList<QVariantMap> published = publishedMetadata(signalsSent);
    QCOMPARE(published.size(), 2);
    for (const QVariantMap &each : published) {
        QCOMPARE(incoherence(each, tracks), QString());
    }

    controller.m_serviceRegistered = false;
    controller.m_objectRegistered = false;
}

void BridgeClientTest::playbackErrorPacketReachesBridgeError() {
    // Mirrored by ffi::error_packet_tests::playback_error_packet_layout_matches_the_qt_decoder.
    BridgeClient client;
    isolateBridgeClient(client);
    const QString message = QStringLiteral(
        "Couldn't play \u201cbad.flac\u201d (Resource not found); skipped it.");
    const QString subject = QStringLiteral("/music/bad.flac");

    // The packet the Rust bridge encodes for an error event: the header,
    // then the error section with the category, the severity, the subject
    // and the message as u32-length UTF-8 strings, and whether the subject
    // failed to play: a skipped track is a warning that did.
    const auto packetWith = [&](quint8 category, quint8 severity, quint8 failedToPlay = 1) {
        const QByteArray text = message.toUtf8();
        const QByteArray subjectText = subject.toUtf8();
        QByteArray payload;
        QDataStream payloadStream(&payload, QIODevice::WriteOnly);
        payloadStream.setByteOrder(QDataStream::LittleEndian);
        payloadStream << category << severity << quint32(subjectText.size());
        payloadStream.writeRawData(subjectText.constData(), static_cast<int>(subjectText.size()));
        payloadStream << quint32(text.size());
        payloadStream.writeRawData(text.constData(), static_cast<int>(text.size()));
        // No system's text.
        payloadStream << quint32(0) << failedToPlay;
        QByteArray packet;
        QDataStream header(&packet, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header << quint32(0xFE550001u) << quint32(16 + payload.size())
               << quint16(BinaryBridgeCodec::SectionError) << quint16(0)
               << quint32(payload.size());
        packet.append(payload);
        return packet;
    };

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWith(BinaryBridgeCodec::ErrorCategoryPlayback,
                            BinaryBridgeCodec::ErrorSeverityWarning),
                 &decoded, &error),
             qPrintable(error));
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    client.processBinarySnapshot(decoded);
    QCOMPARE(errors.count(), 1);
    QCOMPARE(errors.at(0).at(0).toString(), message);
    QCOMPARE(errors.at(0).at(1).toInt(), int(BinaryBridgeCodec::ErrorCategoryPlayback));
    QCOMPARE(errors.at(0).at(2).toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(errors.at(0).at(3).toString(), subject);
    QCOMPARE(errors.at(0).at(5).toBool(), true);

    // An error about a file that did not fail to play, such as one that
    // stays open, does not tell that it did, whatever its severity.
    decoded = {};
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
        packetWith(BinaryBridgeCodec::ErrorCategoryPlayback, BinaryBridgeCodec::ErrorSeverityError, 0),
        &decoded, &error));
    QVERIFY(!decoded.errorFailedToPlay);
    client.processBinarySnapshot(decoded);
    QCOMPARE(errors.count(), 2);
    QCOMPARE(errors.at(1).at(2).toInt(), int(BinaryBridgeCodec::ErrorSeverityError));
    QCOMPARE(errors.at(1).at(5).toBool(), false);
    decoded.errorMessage = QStringLiteral("Import skipped all entries. [unsupported-mogg]");
    client.processBinarySnapshot(decoded);
    QCOMPARE(errors.count(), 3);
    QVERIFY(errors.last().at(0).toString().contains(QStringLiteral("unencrypted Ogg Vorbis")));
    decoded.errorMessage = QStringLiteral("Import skipped all entries. [video-no-audio]");
    client.processBinarySnapshot(decoded);
    QVERIFY(errors.last().at(0).toString().contains(QStringLiteral("without audio tracks")));
    // A flag past 1 is refused.
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWith(1, 0, 2), &decoded, &error));

    // Every category and severity Rust sends decodes; values past them do not.
    for (quint8 category = 0; category <= BinaryBridgeCodec::ErrorCategoryLast; ++category) {
        decoded = {};
        QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
            packetWith(category, BinaryBridgeCodec::ErrorSeverityError), &decoded, &error));
        QCOMPARE(decoded.errorCategory, category);
        QCOMPARE(decoded.errorSeverity, quint8(BinaryBridgeCodec::ErrorSeverityError));
    }
    QCOMPARE(int(BinaryBridgeCodec::ErrorCategoryLast), 6);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWith(BinaryBridgeCodec::ErrorCategoryLast + 1, 0), &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWith(0, 2), &decoded, &error));
}

// A failed save's title and the system's text come as fields of their own:
// Recent Issues shows the text apart, and the log has both.
void BridgeClientTest::anErrorsSystemTextReachesBridgeErrorApart() {
    // Mirrored by ffi::error_packet_tests::an_errors_system_text_is_sent_apart_from_its_message.
    const QString message = QStringLiteral("Settings couldn\u2019t be saved");
    const QString subject = QStringLiteral("/c/settings.txt");
    const QString detail = QStringLiteral("failed to replace /c/settings.txt: Permission denied (os error 13)");
    QByteArray payload;
    QDataStream payloadStream(&payload, QIODevice::WriteOnly);
    payloadStream.setByteOrder(QDataStream::LittleEndian);
    payloadStream << quint8(BinaryBridgeCodec::ErrorCategorySettings) << quint8(BinaryBridgeCodec::ErrorSeverityError);
    for (const QString &text : {subject, message, detail}) {
        const QByteArray utf8 = text.toUtf8();
        payloadStream << quint32(utf8.size());
        payloadStream.writeRawData(utf8.constData(), static_cast<int>(utf8.size()));
    }
    // No track that failed to play.
    payloadStream << quint8(0);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packetWithSection(BinaryBridgeCodec::SectionError, payload),
                                                     &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.errorMessage, message);
    QCOMPARE(decoded.errorDetail, detail);

    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    client.processBinarySnapshot(decoded);
    QCOMPARE(errors.count(), 1);
    QCOMPARE(errors.at(0).at(0).toString(), message);
    QCOMPARE(errors.at(0).at(3).toString(), subject);
    QCOMPARE(errors.at(0).at(4).toString(), detail);
    QCOMPARE(errors.at(0).at(5).toBool(), false);
    // The log keeps the line it had: the title, the system's text, the file.
    const QString logged = client.m_diagnosticsLines.join(QLatin1Char('\n'));
    QVERIFY2(logged.contains(QStringLiteral("[settings] error: Settings couldn\u2019t be saved: failed to replace "
                                            "/c/settings.txt: Permission denied (os error 13) (/c/settings.txt)")),
             qPrintable(logged));

    // A section without whether its subject failed to play, as an older
    // backend sent it, is refused, and one without the system's text too.
    payload.chop(1);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWithSection(BinaryBridgeCodec::SectionError, payload),
                                                     &decoded, &error));
    payload.chop(4 + detail.toUtf8().size());
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWithSection(BinaryBridgeCodec::SectionError, payload),
                                                     &decoded, &error));
}

namespace {

// The packet the Rust relay encodes when the backend stops without being asked
// to: the error section with the reason, then an empty stopped section.
QByteArray backendFailurePacket(const QString &message) {
    const QByteArray text = message.toUtf8();
    QByteArray payload;
    QDataStream payloadStream(&payload, QIODevice::WriteOnly);
    payloadStream.setByteOrder(QDataStream::LittleEndian);
    // A system error with no subject, no system's text, and no track that
    // failed to play.
    payloadStream << quint8(0) << quint8(1) << quint32(0) << quint32(text.size());
    payload.append(text);
    payload.append(QByteArray(5, '\0'));
    QByteArray packet;
    QDataStream stream(&packet, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << quint32(0xFE550001u) << quint32(20 + payload.size())
           << quint16(BinaryBridgeCodec::SectionError | BinaryBridgeCodec::SectionStopped)
           << quint16(0) << quint32(payload.size());
    stream.writeRawData(payload.constData(), static_cast<int>(payload.size()));
    stream << quint32(0);
    return packet;
}

} // namespace

void BridgeClientTest::backendFailurePacketShowsStoppedState() {
    // Mirrored by ffi::error_packet_tests::failure_packet_layout_matches_the_qt_decoder.
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_bridgeShutdownRequested = false;
    client.m_connected = true;
    const QString message = QStringLiteral("The Ferrous backend stopped.");

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(
        BinaryBridgeCodec::decodeSnapshotPacket(backendFailurePacket(message), &decoded, &error),
        qPrintable(error));
    QSignalSpy failures(&client, &BridgeClient::backendFailureChanged);
    QSignalSpy connection(&client, &BridgeClient::connectedChanged);
    client.processBinarySnapshot(decoded);
    QCOMPARE(failures.count(), 1);
    QCOMPARE(client.backendFailure(), message);
    QCOMPARE(client.property("backendFailure").toString(), message);
    QCOMPARE(connection.count(), 1);
    QVERIFY(!client.connected());

    // The first reason stays.
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(
        backendFailurePacket(QStringLiteral("later")), &decoded, &error));
    client.processBinarySnapshot(decoded);
    QCOMPARE(failures.count(), 1);
    QCOMPARE(client.backendFailure(), message);
}

void BridgeClientTest::requestedStopIsNotABackendFailure() {
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(client.m_bridgeShutdownRequested);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    decoded.hasStopped = true;
    QSignalSpy failures(&client, &BridgeClient::backendFailureChanged);
    client.processBinarySnapshot(decoded);
    QCOMPARE(failures.count(), 0);
    QVERIFY(client.backendFailure().isEmpty());
}

// Since #188 a command to a stopped backend fails rather than vanishing;
// the backend's failure says why, so each command adds no Recent Issues
// entry of its own (#622), only a line in the diagnostics log.
void BridgeClientTest::commandsToAStoppedBackendFailWithoutRepeatingWhy() {
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);

    // Stop the backend behind the client's back, as if it had ended on its own.
    const QByteArray shutdown =
        BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdShutdown);
    QVERIFY(ferrous_ffi_bridge_send_binary(
        client.m_ffiBridge,
        reinterpret_cast<const std::uint8_t *>(shutdown.constData()),
        static_cast<std::size_t>(shutdown.size())));
    QTRY_VERIFY_WITH_TIMEOUT(!client.backendFailure().isEmpty(), 10000);
    QVERIFY(!client.connected());
    QVERIFY(client.backendFailure().contains(QStringLiteral("stopped unexpectedly")));

    // Once the backend thread has ended, commands fail, into the log only.
    const qsizetype errorsBefore = errors.count();
    const QByteArray snapshot =
        BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdRequestSnapshot);
    QTRY_VERIFY_WITH_TIMEOUT(!client.sendBinaryCommand(snapshot), 10000);
    QCOMPARE(errors.count(), errorsBefore);
    const QString log = client.m_diagnosticsLines.join(QLatin1Char('\n'));
    QVERIFY2(log.contains(QStringLiteral("command not sent: the backend has stopped (bytes=%1)")
                              .arg(snapshot.size())),
             qPrintable(log));
}

void BridgeClientTest::aBackendThatCannotStartIsABackendFailure() {
    // The reason comes from the backend, as ferrous_ffi_bridge_create gives it.
    const QString reason = QStringLiteral("failed to start the bridge thread: no threads in this test");
    {
        const ScopedFailingBridgeStart failing(reason);
        BridgeClient client;
        QSignalSpy errors(&client, &BridgeClient::bridgeError);
        QSignalSpy finished(&client, &BridgeClient::stateSaveFinished);
        QCOMPARE(client.m_ffiBridge, nullptr);
        QVERIFY(!client.connected());
        // The state a backend that stops on its own leaves, with the reason.
        QCOMPARE(client.backendFailure(),
                 QStringLiteral("The playback engine couldn\u2019t start: %1. "
                                "Restart Ferrous to try again.")
                     .arg(reason));

        // Commands fail as they do once the backend has stopped: into the
        // log, as the failure already says why.
        QVERIFY(!client.sendBinaryCommand(
            BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdRequestSnapshot)));
        QCOMPARE(errors.count(), 0);
        const QString log = client.m_diagnosticsLines.join(QLatin1Char('\n'));
        QVERIFY2(log.contains(QStringLiteral("command not sent: the backend has stopped (bytes=")),
                 qPrintable(log));
        // Quitting does not wait for a save that cannot happen.
        const quint32 save = client.saveStateBeforeQuit();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).value<quint32>(), save);
        QVERIFY(!finished.at(0).at(1).toBool());
    }

    // Without a reason, it still says what failed and what to do.
    const ScopedFailingBridgeStart failing{QString()};
    BridgeClient client;
    QCOMPARE(client.m_ffiBridge, nullptr);
    QCOMPARE(client.backendFailure(),
             QStringLiteral("The playback engine couldn\u2019t start. Restart Ferrous to try again."));
}

void BridgeClientTest::quittingSendsNothingToTheStoppedBackend() {
    auto client = std::make_unique<BridgeClient>();
    QVERIFY(client->m_ffiBridge != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(client->connected(), 10000);
    // Playback confirms its stop only once it has started, which waits for
    // the GStreamer registry: the first bridge of a test process rebuilds it,
    // where it has none of the build's tests to read.
    // As long as a rebuild may take a loaded machine.
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(qEnvironmentVariable("GST_REGISTRY")), 60000);
    const QString logPath = client->diagnosticsLogPath();
    QVERIFY(!logPath.isEmpty());
    QSignalSpy errors(client.get(), &BridgeClient::bridgeError);
    QSignalSpy failures(client.get(), &BridgeClient::backendFailureChanged);

    // As the main window's close handler and MPRIS Quit stop the backend.
    client->shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(!client->connected(), 10000);
    // The backend's thread has ended, so nothing sent from here on reaches it.
    const QByteArray snapshot =
        BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdRequestSnapshot);
    QTRY_VERIFY_WITH_TIMEOUT(
        !ferrous_ffi_bridge_send_binary(
            client->m_ffiBridge,
            reinterpret_cast<const std::uint8_t *>(snapshot.constData()),
            static_cast<std::size_t>(snapshot.size())),
        10000);
    const QString backendFailure = client->backendFailure();

    // The application ends, and the client with it.
    client.reset();
    QStringList reported;
    for (const QList<QVariant> &error : std::as_const(errors)) {
        reported.push_back(error.at(0).toString());
    }
    QVERIFY2(reported.isEmpty(), qPrintable(reported.join(QStringLiteral("; "))));
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly | QIODevice::Text));
    const QByteArray logged = log.readAll();
    QVERIFY2(!logged.contains("failed to send command"), logged.constData());
    // The stop was asked for, so it is no failure.
    QVERIFY2(backendFailure.isEmpty(), qPrintable(backendFailure));
    QCOMPARE(failures.count(), 0);
    QVERIFY2(!logged.contains("backend stopped"), logged.constData());
}

void BridgeClientTest::eachTestStartsWithEmptyUserDirectories_data() {
    QTest::addColumn<double>("dbRange");
    // Each row runs as a test of its own: the second must not see the first's save.
    QTest::newRow("first") << 111.0;
    QTest::newRow("second") << 117.0;
}

void BridgeClientTest::eachTestStartsWithEmptyUserDirectories() {
    QFETCH(double, dbRange);
    for (const char *variable : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"}) {
        const QDir dir(QDir(qEnvironmentVariable(variable)).filePath(QStringLiteral("ferrous")));
        const QStringList left =
            dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        QVERIFY2(left.isEmpty(), qPrintable(QStringLiteral("%1 holds an earlier test's %2")
                                                .arg(QLatin1String(variable),
                                                     left.join(QStringLiteral(", ")))));
    }

    auto client = std::make_unique<BridgeClient>();
    QVERIFY(client->m_ffiBridge != nullptr);
    QSignalSpy snapshots(client.get(), &BridgeClient::snapshotChanged);
    QVERIFY(snapshots.wait(5000));
    QCOMPARE(client->dbRange(), 132.0);
    client->setDbRange(dbRange);
    client.reset();

    QFile settings(QDir(qEnvironmentVariable("XDG_CONFIG_HOME"))
                       .filePath(QStringLiteral("ferrous/settings.txt")));
    QVERIFY(settings.open(QIODevice::ReadOnly));
    const QByteArray saved = settings.readAll();
    QVERIFY2(saved.contains(QStringLiteral("db_range=%1\n").arg(dbRange, 0, 'f', 2).toUtf8()),
        saved.constData());
}

void BridgeClientTest::destroyingTheClientWaitsForTheBackendsFinalSave() {
    const QDir configDir(QDir(qEnvironmentVariable("XDG_CONFIG_HOME")).filePath(QStringLiteral("ferrous")));
    // Back to back, as consecutive tests and app runs save the same file.
    for (const double dbRange : {111.0, 117.0}) {
        auto client = std::make_unique<BridgeClient>();
        QVERIFY(client->m_ffiBridge != nullptr);
        client->setDbRange(dbRange);
        client.reset();

        QFile settings(configDir.filePath(QStringLiteral("settings.txt")));
        QVERIFY(settings.open(QIODevice::ReadOnly));
        const QByteArray saved = settings.readAll();
        QVERIFY2(saved.contains(QStringLiteral("db_range=%1\n").arg(dbRange, 0, 'f', 2).toUtf8()),
            saved.constData());
    }
    const QStringList leftovers = configDir.entryList(
        {QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden);
    QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(QStringLiteral(", "))));
}

void BridgeClientTest::settingDefaultsAreANewBackendsSettings() {
    // Each test starts with empty user directories: no settings file.
    auto client = std::make_unique<BridgeClient>();
    QVERIFY(client->m_ffiBridge != nullptr);
    QSignalSpy snapshots(client.get(), &BridgeClient::snapshotChanged);
    QVERIFY(snapshots.wait(5000));
    // Configure Ferrous's Defaults: what the backend starts with.
    const QVariantMap defaults = client->settingDefaults();
    QCOMPARE(defaults.size(), 31);
    QCOMPARE(defaults.value(QStringLiteral("includeVideos")), QVariant(false));
    QCOMPARE(defaults.value(QStringLiteral("showFrequencyLegend")), QVariant(true));
    QCOMPARE(defaults.value(QStringLiteral("audioOutputId")).toString(), QString());
    QCOMPARE(defaults.value(QStringLiteral("pauseOnOutputDisconnect")), QVariant(true));
    // The level meter is off for new installs.
    QCOMPARE(defaults.value(QStringLiteral("showLevelMeter")), QVariant(false));
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it) {
        const QVariant actual = client->property(qPrintable(it.key()));
        QVERIFY2(actual.isValid(), qPrintable(it.key()));
        QVERIFY2(actual == it.value() || (actual.canConvert<double>()
                     && qFuzzyCompare(actual.toDouble() + 1.0, it.value().toDouble() + 1.0)),
            qPrintable(QStringLiteral("%1: %2, default %3")
                           .arg(it.key(), actual.toString(), it.value().toString())));
    }
}

void BridgeClientTest::theDynamicRangeKeepsTheBackendsWholeRange() {
    // The backend keeps 50 to 150 dB, its default 132 among them; the client
    // once cut everything past 120.
    auto client = std::make_unique<BridgeClient>();
    QVERIFY(client->m_ffiBridge != nullptr);
    client->setDbRange(132.0);
    QCOMPARE(client->dbRange(), 132.0);
    client->setDbRange(150.0);
    QCOMPARE(client->dbRange(), 150.0);
    client->setDbRange(400.0);
    QCOMPARE(client->dbRange(), 150.0);
    client->setDbRange(10.0);
    QCOMPARE(client->dbRange(), 50.0);
    client->setDbRange(145.0);
    client.reset();
    QFile settings(QDir(qEnvironmentVariable("XDG_CONFIG_HOME"))
                       .filePath(QStringLiteral("ferrous/settings.txt")));
    QVERIFY(settings.open(QIODevice::ReadOnly));
    const QByteArray saved = settings.readAll();
    QVERIFY2(saved.contains("db_range=145.00\n"), saved.constData());
}

void BridgeClientTest::saveBeforeQuitReportsAFailedSaveAndSavesOnRetry() {
    QDir configDir(QDir(qEnvironmentVariable("XDG_CONFIG_HOME")).filePath(QStringLiteral("ferrous")));
    const QString settingsPath = configDir.filePath(QStringLiteral("settings.txt"));
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QSignalSpy finished(&client, &BridgeClient::stateSaveFinished);

    // A second request sent before the first is answered: each answer
    // carries the ID of its own request.
    const quint32 first = client.saveStateBeforeQuit();
    const quint32 second = client.saveStateBeforeQuit();
    QVERIFY(first != 0);
    QVERIFY(second != first);
    QTRY_COMPARE(finished.count(), 2);
    QCOMPARE(finished.at(0).at(0).value<quint32>(), first);
    QVERIFY2(finished.at(0).at(1).toBool(), qPrintable(finished.at(0).at(2).toMap().value(QStringLiteral("detail")).toString()));
    QCOMPARE(finished.at(1).at(0).value<quint32>(), second);
    QVERIFY2(finished.at(1).at(1).toBool(), qPrintable(finished.at(1).at(2).toMap().value(QStringLiteral("detail")).toString()));
    QVERIFY(QFileInfo(settingsPath).isFile());
    finished.clear();

    // Nothing can be renamed over a directory, as when the disk is full.
    QVERIFY(QFile::remove(settingsPath));
    QVERIFY(configDir.mkdir(QStringLiteral("settings.txt")));
    const auto unblock = qScopeGuard([&configDir]() {
        configDir.rmdir(QStringLiteral("settings.txt"));
    });
    client.setDbRange(103.0);
    const quint32 failing = client.saveStateBeforeQuit();
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).value<quint32>(), failing);
    QVERIFY(!finished.at(0).at(1).toBool());
    // The settings alone, with no cause the dialog can name, and the
    // system's text, which names the file.
    const QVariantMap failure = finished.at(0).at(2).toMap();
    QCOMPARE(failure.value(QStringLiteral("settings")).toBool(), true);
    QCOMPARE(failure.value(QStringLiteral("queue")).toBool(), false);
    QCOMPARE(failure.value(QStringLiteral("scrobbles")).toBool(), false);
    QCOMPARE(failure.value(QStringLiteral("cause")).toString(), QString());
    const QString detail = failure.value(QStringLiteral("detail")).toString();
    QVERIFY2(detail.startsWith(QStringLiteral("failed to replace ")), qPrintable(detail));
    QVERIFY2(detail.contains(settingsPath), qPrintable(detail));

    // Retry once the cause is gone.
    QVERIFY(configDir.rmdir(QStringLiteral("settings.txt")));
    const quint32 retry = client.saveStateBeforeQuit();
    QTRY_COMPARE(finished.count(), 2);
    QCOMPARE(finished.at(1).at(0).value<quint32>(), retry);
    QVERIFY2(finished.at(1).at(1).toBool(), qPrintable(finished.at(1).at(2).toMap().value(QStringLiteral("detail")).toString()));
    QFile settings(settingsPath);
    QVERIFY(settings.open(QIODevice::ReadOnly));
    const QByteArray saved = settings.readAll();
    QVERIFY2(saved.contains("db_range=103.00\n"), saved.constData());
}

void BridgeClientTest::saveBeforeQuitFailsWhenTheBackendHasStopped() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    client.setBackendFailure(QStringLiteral("The Ferrous backend stopped unexpectedly."));
    QSignalSpy finished(&client, &BridgeClient::stateSaveFinished);

    const quint32 requestId = client.saveStateBeforeQuit();

    // Answered later, as the backend would answer.
    QCOMPARE(finished.count(), 0);
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).value<quint32>(), requestId);
    QVERIFY(requestId != 0);
    QVERIFY(!finished.at(0).at(1).toBool());
    const QVariantMap failure = finished.at(0).at(2).toMap();
    QCOMPARE(failure.value(QStringLiteral("settings")).toBool(), true);
    QCOMPARE(failure.value(QStringLiteral("queue")).toBool(), true);
    QCOMPARE(failure.value(QStringLiteral("scrobbles")).toBool(), false);
    QCOMPARE(failure.value(QStringLiteral("cause")).toString(), QStringLiteral("engineStopped"));
    QCOMPARE(failure.value(QStringLiteral("detail")).toString(), QString());
}

// The answer to a save before quitting carries what could not be saved
// and why, and in which folder, as values, which the dialog puts in words;
// it never reads the system's text for them.
void BridgeClientTest::aFailedSaveBeforeQuitDecodesWhatAndWhy() {
    // Mirrored by ffi::tests::a_save_before_quitting_is_answered_as_the_qt_decoder_reads_it.
    using Reason = BinaryBridgeCodec::QuitSaveReason;
    const auto packetWith = [](quint8 saved, quint8 subjects, const QList<Reason> &reasons,
                               const QByteArray &detail) {
        QByteArray payload;
        QDataStream payloadStream(&payload, QIODevice::WriteOnly);
        payloadStream.setByteOrder(QDataStream::LittleEndian);
        payloadStream << quint32(5) << saved << subjects << quint8(reasons.size());
        for (const Reason &reason : reasons) {
            const QByteArray folder = reason.folder.toUtf8();
            payloadStream << reason.cause << quint32(folder.size());
            payloadStream.writeRawData(folder.constData(), static_cast<int>(folder.size()));
        }
        payloadStream << quint32(detail.size());
        payloadStream.writeRawData(detail.constData(), static_cast<int>(detail.size()));
        return packetWithSection(BinaryBridgeCodec::SectionStateSaved, payload);
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    const QList<Reason> reasons{{BinaryBridgeCodec::QuitSaveCausePermission, QStringLiteral("/c/ferrous")},
                                {BinaryBridgeCodec::QuitSaveCauseNoSpace, QString()}};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                 packetWith(0, 0b101, reasons, QByteArrayLiteral("a: denied\nb: full")), &decoded, &error),
             qPrintable(error));
    QVERIFY(decoded.hasStateSaved);
    QCOMPARE(decoded.stateSaveRequestId, quint32(5));
    QVERIFY(!decoded.stateSaved);
    QCOMPARE(decoded.stateSaveReasons, reasons);

    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy finished(&client, &BridgeClient::stateSaveFinished);
    client.processBinarySnapshot(decoded);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).value<quint32>(), quint32(5));
    QCOMPARE(finished.at(0).at(1).toBool(), false);
    const QVariantMap failure = finished.at(0).at(2).toMap();
    QCOMPARE(failure.value(QStringLiteral("settings")).toBool(), true);
    QCOMPARE(failure.value(QStringLiteral("queue")).toBool(), false);
    QCOMPARE(failure.value(QStringLiteral("scrobbles")).toBool(), true);
    QCOMPARE(failure.value(QStringLiteral("reasons")).toList(),
             (QVariantList{QVariantMap{{QStringLiteral("cause"), QStringLiteral("permission")},
                                       {QStringLiteral("folder"), QStringLiteral("/c/ferrous")}},
                           QVariantMap{{QStringLiteral("cause"), QStringLiteral("noSpace")},
                                       {QStringLiteral("folder"), QString()}}}));
    QVERIFY(!failure.contains(QStringLiteral("cause")));
    QCOMPARE(failure.value(QStringLiteral("detail")).toString(), QStringLiteral("a: denied\nb: full"));

    // Each cause the backend sends has its code; none for Other.
    const QList<QPair<quint8, QString>> causes{
        {BinaryBridgeCodec::QuitSaveCauseOther, QString()},
        {BinaryBridgeCodec::QuitSaveCausePermission, QStringLiteral("permission")},
        {BinaryBridgeCodec::QuitSaveCauseReadOnlyFileSystem, QStringLiteral("readOnlyFileSystem")},
        {BinaryBridgeCodec::QuitSaveCauseNoSpace, QStringLiteral("noSpace")},
        {BinaryBridgeCodec::QuitSaveCauseBusy, QStringLiteral("busy")},
        {BinaryBridgeCodec::QuitSaveCauseNotLoaded, QStringLiteral("notLoaded")},
    };
    for (const auto &[cause, code] : causes) {
        QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(
                     packetWith(0, BinaryBridgeCodec::QuitSaveSettings, {{cause, QString()}}, {}), &decoded, &error),
                 qPrintable(error));
        const QVariantList mapped = BridgeClient::quitSaveFailureMap(decoded.stateSaveSubjects,
                                                                     decoded.stateSaveReasons, decoded.stateSaveDetail)
                                        .value(QStringLiteral("reasons"))
                                        .toList();
        QCOMPARE(mapped.size(), 1);
        QCOMPARE(mapped.at(0).toMap().value(QStringLiteral("cause")).toString(), code);
    }

    // A success says nothing failed.
    QVERIFY(BinaryBridgeCodec::decodeSnapshotPacket(packetWith(1, 0, {}, {}), &decoded, &error));
    QVERIFY(decoded.stateSaved);
    QVERIFY(decoded.stateSaveReasons.isEmpty());
    client.processBinarySnapshot(decoded);
    QCOMPARE(finished.count(), 2);
    QVERIFY(finished.at(1).at(2).toMap().isEmpty());

    // Bits, causes and more reasons than Rust sends are refused, as is a
    // folder longer than the bytes left.
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(packetWith(0, 0b1000, {}, {}), &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWith(0, 1, {{BinaryBridgeCodec::QuitSaveCauseLast + 1, QString()}}, {}), &decoded, &error));
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWith(0, 1, QList<Reason>(BinaryBridgeCodec::QuitSaveReasonsMax + 1), {}), &decoded, &error));
    QByteArray cutFolder;
    QDataStream cutFolderStream(&cutFolder, QIODevice::WriteOnly);
    cutFolderStream.setByteOrder(QDataStream::LittleEndian);
    // The settings, one reason, Permission, and a folder of 100 bytes that
    // has 1.
    cutFolderStream << quint32(5) << quint8(0) << quint8(1) << quint8(1) << quint8(1) << quint32(100);
    cutFolderStream.writeRawData("x", 1);
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(
        packetWithSection(BinaryBridgeCodec::SectionStateSaved, cutFolder), &decoded, &error));
}

void BridgeClientTest::analysisFrameTellsAFileThatEndsEarly() {
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(!client.waveformEndsEarly());
    // [len u32][magic][rate u32][flags][waveform len u16][coverage ms u32]
    // [rows u16][bins u16][seq u32][channels][track token u64]: 29 bytes
    // after the length.
    const auto frame = [](quint8 flags, quint32 coverageMillis, quint32 seq, quint64 token) {
        QByteArray bytes;
        QDataStream out(&bytes, QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        out << quint32(29) << quint8(0xA1) << quint32(44100) << flags << quint16(0)
            << coverageMillis << quint16(0) << quint16(0) << seq << quint8(0) << token;
        return bytes;
    };
    const auto playing = [&client](quint64 token) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.playback.present = true;
        snapshot.playback.state = 1;
        snapshot.playback.trackToken = token;
        snapshot.playback.currentPath = QStringLiteral("/music/%1.flac").arg(token);
        QVERIFY(client.processBinarySnapshot(snapshot));
    };
    playing(4);
    client.processAnalysisBytes(frame(0x10, 242000, 1, 4));
    QVERIFY(client.waveformEndsEarly());
    QVERIFY(!client.waveformComplete());
    QCOMPARE(client.waveformCoverageSeconds(), 242.0);
    // A frame without flags, as for the next track, clears it.
    client.processAnalysisBytes(frame(0x00, 0, 2, 4));
    QVERIFY(!client.waveformEndsEarly());
    QCOMPARE(client.waveformCoverageSeconds(), 0.0);

    // The track before's cut and coverage, sent before the bridge heard of
    // the next track, are not the next one's, also when it plays the same
    // file again: the next track covers nothing until its own frame comes
    // (the seek bar drew the track before's waveform over it until then).
    client.processAnalysisBytes(frame(0x10, 242000, 3, 4));
    QVERIFY(client.waveformEndsEarly());
    playing(5);
    QVERIFY(!client.waveformEndsEarly());
    QCOMPARE(client.waveformCoverageSeconds(), 0.0);
    client.processAnalysisBytes(frame(0x10, 242000, 4, 4));
    QVERIFY(!client.waveformEndsEarly());
    QCOMPARE(client.waveformCoverageSeconds(), 0.0);
    // The track's own frame tells of its own cut.
    client.processAnalysisBytes(frame(0x10, 100000, 5, 5));
    QVERIFY(client.waveformEndsEarly());
    QCOMPARE(client.waveformCoverageSeconds(), 100.0);
    // A whole waveform is the track's own too: the next track, before its
    // frame, has none.
    client.processAnalysisBytes(frame(0x08, 0, 6, 5));
    QVERIFY(client.waveformComplete());
    playing(6);
    QVERIFY(!client.waveformComplete());
    QCOMPARE(client.waveformCoverageSeconds(), 0.0);
    // A frame of a track whose playback has not come yet, as when Next is
    // pressed twice quickly, is not the playing track's, nor the one between,
    // but is kept for its own: a whole waveform read from the cache is sent
    // once.
    client.processAnalysisBytes(frame(0x08, 0, 7, 8));
    QVERIFY(!client.waveformComplete());
    playing(7);
    QVERIFY(!client.waveformComplete());
    // Notices already queued are delivered first, so that the one counted
    // is the track change's.
    QCoreApplication::sendPostedEvents(&client, QEvent::MetaCall);
    QSignalSpy analysisChanged(&client, &BridgeClient::analysisChanged);
    playing(8);
    QVERIFY(client.waveformComplete());
    QTRY_VERIFY(analysisChanged.count() > 0);
    // Once the queue empties, no track plays (token 0): the last track's
    // waveform is not told before the analysis is reset.
    BinaryBridgeCodec::DecodedSnapshot emptied;
    emptied.playback.present = true;
    emptied.playback.state = 0;
    emptied.playback.trackToken = 0;
    QVERIFY(client.processBinarySnapshot(emptied));
    QVERIFY(!client.waveformComplete());
}

// The overview of a file its decoders cannot read ends whole and empty
// (#776): its frame, with no peaks, drops those of the track before, which
// the client keeps until the next track's come, so that they are not drawn
// across it.
void BridgeClientTest::analysisFrameOfAWholeEmptyOverviewDropsThePeaksBefore() {
    BridgeClient client;
    isolateBridgeClient(client);
    // [len u32][magic][rate u32][flags][waveform len u16][coverage ms u32]
    // [rows u16][bins u16][seq u32][channels][track token u64]: 29 bytes
    // after the length, then the peaks.
    const auto frame = [](quint8 flags, const QByteArray &peaks, quint32 coverageMillis, quint32 seq,
                          quint64 token) {
        QByteArray bytes;
        QDataStream out(&bytes, QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        out << quint32(29 + peaks.size()) << quint8(0xA1) << quint32(44100) << flags
            << quint16(peaks.size()) << coverageMillis << quint16(0) << quint16(0) << seq << quint8(0)
            << token;
        bytes.append(peaks);
        return bytes;
    };
    const auto playing = [&client](quint64 token) {
        BinaryBridgeCodec::DecodedSnapshot snapshot;
        snapshot.playback.present = true;
        snapshot.playback.state = 1;
        snapshot.playback.trackToken = token;
        snapshot.playback.currentPath = QStringLiteral("/music/%1.flac").arg(token);
        QVERIFY(client.processBinarySnapshot(snapshot));
    };
    constexpr quint8 waveform = 0x01;
    constexpr quint8 complete = 0x08;
    playing(4);
    const QByteArray peaks(64, '\x40');
    client.processAnalysisBytes(frame(waveform | complete, peaks, 60000, 1, 4));
    QCOMPARE(client.waveformPeaksPacked(), peaks);
    QVERIFY(client.waveformComplete());

    // The next track, before its overview: the peaks stay, covering none.
    playing(5);
    client.processAnalysisBytes(frame(0x00, QByteArray(), 0, 2, 5));
    QCOMPARE(client.waveformPeaksPacked(), peaks);
    QVERIFY(!client.waveformComplete());

    client.processAnalysisBytes(frame(waveform | complete, QByteArray(), 0, 3, 5));
    QVERIFY(client.waveformPeaksPacked().isEmpty());
    QVERIFY(client.waveformComplete());
    QCOMPARE(client.waveformCoverageSeconds(), 0.0);
}

void BridgeClientTest::spectrogramOverlaySettingsApplyFromSnapshot() {
    BridgeClient client;
    isolateBridgeClient(client);

    // Defaults should be false.
    QCOMPARE(client.showSpectrogramCrosshair(), false);
    QCOMPARE(client.showSpectrogramScale(), false);
    QCOMPARE(client.preventDisplaySleepInFullscreen(), true);
    // Off by default, as in the Rust settings.
    QCOMPARE(client.showLevelMeter(), false);

    // Apply a snapshot with both enabled.
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.showSpectrogramCrosshair = true;
    snapshot.settings.showSpectrogramScale = true;
    snapshot.settings.preventDisplaySleepInFullscreen = false;
    snapshot.settings.showLevelMeter = false;
    QVERIFY(client.processBinarySnapshot(snapshot));

    QCOMPARE(client.showSpectrogramCrosshair(), true);
    QCOMPARE(client.showSpectrogramScale(), true);
    QCOMPARE(client.preventDisplaySleepInFullscreen(), false);
    QCOMPARE(client.showLevelMeter(), false);

    // Apply a snapshot with both disabled.
    snapshot.settings.showSpectrogramCrosshair = false;
    snapshot.settings.showSpectrogramScale = false;
    snapshot.settings.preventDisplaySleepInFullscreen = true;
    snapshot.settings.showLevelMeter = true;
    QVERIFY(client.processBinarySnapshot(snapshot));

    QCOMPARE(client.showSpectrogramCrosshair(), false);
    QCOMPARE(client.showSpectrogramScale(), false);
    QCOMPARE(client.preventDisplaySleepInFullscreen(), true);
    QCOMPARE(client.showLevelMeter(), true);
}

void BridgeClientTest::spectrogramOverlaySettingsDecodeFromBinaryPayload() {
    // Build a settings section payload matching the Rust encode layout:
    // volume(f32), fftSize(u32), viewMode(u8), dbRange(f32),
    // logScale(u8), showFps(u8), sortMode(i32), sysMC(u8),
    // viewerFS(u8), displayMode(u8), crosshair(u8), scale(u8),
    // channelButtons(u8), zoomEnabled(u8), preventDisplaySleep(u8).
    QByteArray settingsPayload;
    QDataStream ds(&settingsPayload, QIODevice::WriteOnly);
    ds.setByteOrder(QDataStream::LittleEndian);
    ds.setFloatingPointPrecision(QDataStream::SinglePrecision);
    ds << float(1.0f);     // volume
    ds << quint32(8192);   // fftSize
    ds << quint8(0);       // spectrogramViewMode
    ds << float(132.0f);   // dbRange
    ds << quint8(0);       // logScale
    ds << quint8(0);       // showFps
    ds << qint32(0);       // librarySortMode
    ds << quint8(1);       // systemMediaControlsEnabled
    ds << quint8(0);       // viewerFullscreenMode
    ds << quint8(0);       // spectrogramDisplayMode
    ds << quint8(1);       // showSpectrogramCrosshair
    ds << quint8(1);       // showSpectrogramScale
    ds << quint8(1);       // channelButtonsVisibility
    ds << quint8(1);       // spectrogramZoomEnabled
    ds << quint8(0);       // preventDisplaySleepInFullscreen
    ds << quint8(0);       // showLevelMeter

    // Wrap in a full snapshot packet:
    // header: magic(u32) + totalLength(u32) + sectionMask(u16) + reserved(u16)
    // section: length(u32) + payload
    const quint32 magic = 0xFE550001u;
    const quint16 mask = 1u << 5; // SectionSettings
    const quint32 sectionLen = static_cast<quint32>(settingsPayload.size());
    const quint32 totalLen = 12 + 4 + sectionLen; // header + section header + payload

    QByteArray packet;
    QDataStream ps(&packet, QIODevice::WriteOnly);
    ps.setByteOrder(QDataStream::LittleEndian);
    ps << magic;
    ps << totalLen;
    ps << mask;
    ps << quint16(0); // reserved
    ps << sectionLen;
    packet.append(settingsPayload);

    // Decode through the real decodeSnapshotPacket path.
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error),
             qPrintable(error));

    QVERIFY(decoded.settings.present);
    QCOMPARE(decoded.settings.showSpectrogramCrosshair, true);
    QCOMPARE(decoded.settings.showSpectrogramScale, true);
    QCOMPARE(decoded.settings.preventDisplaySleepInFullscreen, false);
    QCOMPARE(decoded.settings.showLevelMeter, false);
    const QByteArray command = BinaryBridgeCodec::encodeCommandU8(BinaryBridgeCodec::CmdSetShowLevelMeter, 0);
    QCOMPARE(command, QByteArray::fromHex("41000100000000"));
    // Verify other fields survived too.
    QCOMPARE(decoded.settings.systemMediaControlsEnabled, true);
    QCOMPARE(decoded.settings.fftSize, 8192);
}

void BridgeClientTest::testMutedChannelsMaskDecoding()
{
    // Build a minimal snapshot packet with a playback section that
    // includes a muted_channels_mask field (u64 LE at the end).
    // Write raw LE bytes to avoid QDataStream floating-point precision quirks.
    QByteArray payload;
    auto appendLe = [&payload](auto value) {
        const auto le = qToLittleEndian(value);
        payload.append(reinterpret_cast<const char *>(&le), sizeof(le));
    };

    appendLe(quint8(1));          // state = Playing
    appendLe(double(10.0));       // position (f64)
    appendLe(double(200.0));      // duration (f64)
    appendLe(float(0.8f));        // volume   (f32)
    appendLe(quint8(0));          // repeat mode
    appendLe(quint8(0));          // shuffle
    appendLe(qint32(2));          // currentQueueIndex
    // u32-prefixed string (path)
    QByteArray pathUtf8 = QStringLiteral("/test.flac").toUtf8();
    appendLe(quint32(pathUtf8.size()));
    payload.append(pathUtf8);
    // muted_channels_mask
    appendLe(quint64(0b10101));   // channels 0, 2, 4 muted

    // Wrap in snapshot packet.
    QByteArray packet;
    QDataStream ps(&packet, QIODevice::WriteOnly);
    ps.setByteOrder(QDataStream::LittleEndian);
    ps << quint32(0xFE550001u);       // magic
    quint32 totalLen = 12 + 4 + payload.size(); // header + section_len + payload
    ps << quint32(totalLen);
    ps << quint16(BinaryBridgeCodec::SectionPlayback); // section mask
    ps << quint16(0);                 // reserved
    ps << quint32(payload.size());
    packet.append(payload);

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.playback.mutedChannelsMask, quint64(0b10101));
}

void BridgeClientTest::currentTrackChannelsExposesDecodedMetadata()
{
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_currentTrackChannels = 6;

    QCOMPARE(client.currentTrackChannels(), 6);
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("6 ch"));
    QVERIFY(client.currentTrackChannelLayoutIconKey().isEmpty());

    // The status bar's names start with a capital, as its other words do.
    client.m_currentTrackChannels = 2;
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("Stereo"));
    client.m_currentTrackChannels = 1;
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("Mono"));
}


void BridgeClientTest::metadataChannelLabelsDecodeOptionalTail()
{
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    auto appendText = [&stream](const QByteArray &value) {
        stream << quint32(value.size());
        stream.writeRawData(value.constData(), value.size());
    };
    appendText("/fixture/surround.wav");
    for (int i = 0; i < 5; ++i) appendText(""); // title, artist, album, album artist, genre
    stream << qint32(0) << quint32(48000) << quint32(0) << quint16(6) << quint16(16);
    appendText("WAV");
    stream << quint32(0);
    appendText("");
    stream << quint64(0); // cover stamp
    stream << quint32(0);
    auto decode = [](const QByteArray &body, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QByteArray packet;
        QDataStream header(&packet, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header << quint32(0xFE550001u) << quint32(16 + body.size())
               << quint16(BinaryBridgeCodec::SectionMetadata) << quint16(0)
               << quint32(body.size());
        packet.append(body);
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(packet, decoded, &error);
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(payload, &decoded)); // Old payloads remain valid.
    QVERIFY(decoded.metadata.channelLabels.isEmpty());
    const QByteArray legacy = payload;
    stream << quint16(6);
    const QStringList positions{"C", "L", "R", "SL", "SR", "LFE"};
    for (const auto &position : positions) appendText(position.toUtf8());
    QVERIFY(decode(payload, &decoded));
    QCOMPARE(decoded.metadata.channelLabels, positions); // Preserve native order.
    QVERIFY(!decode(payload.first(payload.size() - 1), &decoded));
    QByteArray mismatched = payload;
    mismatched[legacy.size()] = 5;
    QVERIFY(!decode(mismatched, &decoded));
    QVERIFY(!decode(payload + QByteArray(1, '\0'), &decoded));
    QVERIFY(decode(legacy + QByteArray(2, '\0'), &decoded));
    QVERIFY(decoded.metadata.channelLabels.isEmpty());
}

void BridgeClientTest::channelLayoutFollowsMatchingMetadataAcrossTracks()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/surround.wav");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.channels = 6;
    snapshot.metadata.channelLabels = {"L", "R", "C", "LFE", "SL", "SR"};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackChannelLabels(), snapshot.metadata.channelLabels);
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("5.1"));
    QCOMPARE(client.currentTrackChannelLayoutIconKey(), QStringLiteral("5.1"));
    QVERIFY(!client.moggLayoutAvailable());
    snapshot.playback.currentPath = QStringLiteral("/fixture/stems.MOGG");
    snapshot.playback.trackToken = 7;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.moggLayoutAvailable());
    QVERIFY(client.currentTrackChannelLabels().isEmpty());
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("6 ch"));
    QVERIFY(client.currentTrackChannelLayoutIconKey().isEmpty());
    QByteArray command;
    client.m_sendCommandOverride = [&](const QByteArray &packet) { command = packet; return true; };
    client.setAutomaticMoggLayout(true);
    QCOMPARE(command, QByteArray::fromHex("650009000000070000000000000001"));
    snapshot.metadata.present = false; // A layout edit sends playback alone.
    snapshot.playback.automaticMoggLayout = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackChannelLabels(), snapshot.metadata.channelLabels);
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("5.1"));
    snapshot.metadata.present = true;
    snapshot.playback.automaticMoggLayout = false;
    snapshot.playback.currentPath = QStringLiteral("/fixture/next.wav");
    QVERIFY(client.processBinarySnapshot(snapshot)); // Stale metadata for prior track.
    QVERIFY(!client.moggLayoutAvailable());
    QCOMPARE(client.currentTrackChannels(), 0);
    QVERIFY(client.currentTrackChannelLabels().isEmpty());
    QVERIFY(client.currentTrackChannelLayoutIconKey().isEmpty());
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.channelLabels = {"L", "R", "C", "LFE", "FLC", "FRC"};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("6 ch"));
    QVERIFY(client.currentTrackChannelLayoutIconKey().isEmpty());
    snapshot.metadata.channelLabels = {"C", "L", "R", "RL", "RR", "LFE"};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackChannelLayoutText(), QStringLiteral("5.1"));
    QCOMPARE(client.currentTrackChannelLayoutIconKey(), QStringLiteral("5.1"));
    QCOMPARE(client.currentTrackChannelLabels(), snapshot.metadata.channelLabels);
}

void BridgeClientTest::metadataTreeKeysDecodeAfterTheChannelLabels()
{
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    auto appendText = [&stream](const QByteArray &value) {
        stream << quint32(value.size());
        stream.writeRawData(value.constData(), value.size());
    };
    appendText("/music/A/Album/01.flac");
    for (int i = 0; i < 5; ++i) appendText("");
    stream << qint32(0) << quint32(44100) << quint32(0) << quint16(2) << quint16(16);
    appendText("FLAC");
    stream << quint32(0);
    appendText("");
    stream << quint64(0) << quint32(1);
    stream << quint16(0); // no channel labels
    auto decode = [](const QByteArray &body, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QByteArray packet;
        QDataStream header(&packet, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header << quint32(0xFE550001u) << quint32(16 + body.size())
               << quint16(BinaryBridgeCodec::SectionMetadata) << quint16(0)
               << quint32(body.size());
        packet.append(body);
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(packet, decoded, &error);
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(payload, &decoded)); // Without keys: none.
    QVERIFY(decoded.metadata.treeKeys.isEmpty());
    const QByteArray withoutKeys = payload;
    const QStringList keys{QStringLiteral("root|/music"), QStringLiteral("artist|/music|A"),
                           QStringLiteral("album|/music|A|Album")};
    stream << quint16(keys.size());
    for (const QString &key : keys) appendText(key.toUtf8());
    QVERIFY(decode(payload, &decoded));
    QCOMPARE(decoded.metadata.treeKeys, keys);
    QVERIFY(!decode(payload.first(payload.size() - 1), &decoded));
    QVERIFY(!decode(payload + QByteArray(1, '\0'), &decoded));
    // More rows than a track can be in is malformed.
    QByteArray tooMany = withoutKeys;
    QDataStream more(&tooMany, QIODevice::Append);
    more.setByteOrder(QDataStream::LittleEndian);
    more << quint16(BinaryBridgeCodec::kMaxTrackTreeKeys + 1);
    for (int i = 0; i <= BinaryBridgeCodec::kMaxTrackTreeKeys; ++i) {
        more << quint32(1);
        more.writeRawData("k", 1);
    }
    QVERIFY(!decode(tooMany, &decoded));
}

void BridgeClientTest::currentTrackTreeKeysFollowTheMetadataOfTheCurrentTrack()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/01.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.treeKeys = {QStringLiteral("root|/music"), QStringLiteral("artist|/music|A"),
                                  QStringLiteral("album|/music|A|Album")};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTreeKeys(), snapshot.metadata.treeKeys);
    // A rescan that regroups the library moves the track's rows, with the
    // track unchanged, and the poll announces them.
    client.m_pollTrackMetadataChanged = false;
    snapshot.metadata.treeKeys = {QStringLiteral("root|/music"), QStringLiteral("artist|/music|B")};
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTreeKeys(), snapshot.metadata.treeKeys);
    QVERIFY(client.m_pollTrackMetadataChanged);
    // Metadata still about the previous track names no rows for the next.
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/02.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackTreeKeys().isEmpty());
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTreeKeys(), snapshot.metadata.treeKeys);
}

void BridgeClientTest::metadataTrackTotalDecodesAfterTheTreeKeys()
{
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    auto appendText = [&stream](const QByteArray &value) {
        stream << quint32(value.size());
        stream.writeRawData(value.constData(), value.size());
    };
    appendText("/music/A/Album/02.flac");
    for (int i = 0; i < 5; ++i) appendText("");
    stream << qint32(0) << quint32(44100) << quint32(0) << quint16(2) << quint16(16);
    appendText("FLAC");
    stream << quint32(0);
    appendText("");
    stream << quint64(0) << quint32(2);
    stream << quint16(0); // no channel labels
    stream << quint16(1);
    appendText("root|/music");
    // The path the library holds the track under, through a link here.
    appendText("/library/A/Album/02.flac");
    auto decode = [](const QByteArray &body, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QByteArray packet;
        QDataStream header(&packet, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header << quint32(0xFE550001u) << quint32(16 + body.size())
               << quint16(BinaryBridgeCodec::SectionMetadata) << quint16(0)
               << quint32(body.size());
        packet.append(body);
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(packet, decoded, &error);
    };
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(payload, &decoded)); // Without a total: unknown.
    QCOMPARE(decoded.metadata.trackTotal, 0);
    stream << quint32(8);
    QVERIFY(decode(payload, &decoded));
    QCOMPARE(decoded.metadata.trackNumber, 2);
    QCOMPARE(decoded.metadata.trackTotal, 8);
    QCOMPARE(decoded.metadata.treeKeys, QStringList{QStringLiteral("root|/music")});
    QCOMPARE(decoded.metadata.libraryPath, QStringLiteral("/library/A/Album/02.flac"));
    QVERIFY(!decoded.metadata.coverNamed);
    QVERIFY(!decode(payload.first(payload.size() - 1), &decoded));
    // Then whether the cover has a cover's name, such as cover.jpg: 0 or 1.
    QVERIFY(decode(payload + QByteArray(1, '\1'), &decoded));
    QVERIFY(decoded.metadata.coverNamed);
    QCOMPARE(decoded.metadata.trackTotal, 8);
    QVERIFY(decode(payload + QByteArray(1, '\0'), &decoded));
    QVERIFY(!decoded.metadata.coverNamed);
    QVERIFY(!decode(payload + QByteArray(1, '\2'), &decoded));
    QVERIFY(!decode(payload + QByteArray(2, '\0'), &decoded));
}

// The library's path for the playing track, which differs from the track's
// own when a link is in one of them (#588), goes with the metadata of the
// track as the tree keys do.
void BridgeClientTest::currentTrackLibraryPathFollowsTheMetadataOfTheCurrentTrack()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/elsewhere/Album/01.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackLibraryPath().isEmpty());
    // The backend found the track in the library, through the link, and
    // the poll announces it.
    client.m_pollTrackMetadataChanged = false;
    snapshot.metadata.libraryPath = QStringLiteral("/music/Album/01.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackLibraryPath(), snapshot.metadata.libraryPath);
    QVERIFY(client.m_pollTrackMetadataChanged);
    // Metadata still about the previous track names no path for the next.
    snapshot.playback.currentPath = QStringLiteral("/elsewhere/Album/02.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackLibraryPath().isEmpty());
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.libraryPath = QStringLiteral("/music/Album/02.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackLibraryPath(), snapshot.metadata.libraryPath);
}

// Whether the playing track's cover has a cover's name, which Replace
// Album Art says the outcome by: the backend says it with the metadata's
// cover, and the iTunes search keeps it with the cover it searched for.
void BridgeClientTest::currentTrackCoverNamedFollowsTheMetadataCover()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/01.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    // Without a cover, nothing is said.
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.currentTrackCoverNamed().isValid());
    snapshot.metadata.coverPath = QStringLiteral("/music/A/Album/cover.jpg");
    snapshot.metadata.coverNamed = true;
    client.m_pollTrackMetadataChanged = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackCoverNamed(), QVariant(true));
    QVERIFY(client.m_pollTrackMetadataChanged);
    // The same cover path, renamed in place by the backend's word.
    snapshot.metadata.coverNamed = false;
    client.m_pollTrackMetadataChanged = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackCoverNamed(), QVariant(false));
    QVERIFY(client.m_pollTrackMetadataChanged);
    // The next track's cover is not known yet: the cover shown stays, and
    // what was said of it.
    snapshot.metadata.coverNamed = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/02.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.currentTrackCoverPath().isEmpty());
    QCOMPARE(client.currentTrackCoverNamed(), QVariant(true));
    // Its own metadata, without art, says nothing.
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.coverPath.clear();
    snapshot.metadata.coverNamed = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.currentTrackCoverPath().isEmpty());
    QVERIFY(!client.currentTrackCoverNamed().isValid());

    // The search keeps the word with the cover it was for, and says none
    // when there was none.
    snapshot.metadata.coverPath = QStringLiteral("/music/A/Album/back.jpg");
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.searchCurrentTrackArtworkSuggestions();
    QCOMPARE(client.itunesArtworkTarget().value(QStringLiteral("coverNamed")), QVariant(false));
    QCOMPARE(client.itunesArtworkTarget().value(QStringLiteral("coverPath")).toString(),
             client.currentTrackCoverPath());
    snapshot.metadata.coverPath.clear();
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.searchCurrentTrackArtworkSuggestions();
    QVERIFY(!client.itunesArtworkTarget().contains(QStringLiteral("coverNamed")));
    client.clearItunesArtworkSuggestions();
}

void BridgeClientTest::currentTrackTotalBelongsToTheCurrentTracksNumber()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/02.flac");
    snapshot.metadata.present = true;
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.trackNumber = 2;
    snapshot.metadata.trackTotal = 8;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackNumber(), 2);
    QCOMPARE(client.currentTrackTotal(), 8);
    // Unknown.
    snapshot.metadata.trackTotal = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTotal(), 0);
    // A total below the number is wrong, and none goes without a number.
    snapshot.metadata.trackTotal = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTotal(), 0);
    snapshot.metadata.trackTotal = 8;
    snapshot.metadata.trackNumber = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTotal(), 0);
    snapshot.metadata.trackNumber = 2;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTotal(), 8);
    // Metadata still about the previous track: its number and total stay
    // together until the next track's own are known (#560).
    snapshot.playback.currentPath = QStringLiteral("/music/A/Album/03.flac");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackNumber(), 2);
    QCOMPARE(client.currentTrackTotal(), 8);
    // The next track's queue row tells its number, and no total.
    QueueRowData row;
    row.title = QStringLiteral("03");
    row.path = snapshot.playback.currentPath;
    row.trackNumber = 3;
    QVERIFY(client.m_queueRowsModel.setRows({row}));
    client.m_queueLength = 1;
    client.m_queuePathFirstIndexStale = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackNumber(), 3);
    QCOMPARE(client.currentTrackTotal(), 0);
    snapshot.metadata.sourcePath = snapshot.playback.currentPath;
    snapshot.metadata.trackNumber = 3;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.currentTrackTotal(), 8);
}

void BridgeClientTest::mutedChannelsKeepEveryBitOfTheMask()
{
    // Bits above the 53 a QML number keeps would be rounded away.
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/surround.wav");
    for (const int unmuted : {0, 5}) {
        snapshot.playback.mutedChannelsMask = ~(quint64{1} << unmuted);
        QVERIFY(client.processBinarySnapshot(snapshot));
        const QList<bool> muted = client.property("mutedChannels").value<QList<bool>>();
        QCOMPARE(muted.size(), 64);
        for (int channel = 0; channel < 64; ++channel) {
            QCOMPARE(muted.at(channel), channel != unmuted);
            QCOMPARE(client.isChannelSilent(channel), channel != unmuted);
        }
    }
}

void BridgeClientTest::channelsAreSilentWhenMutedOrLeftOutBySolos()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/surround.wav");
    // Channels 0 and 1 are soloed, and 1 and 2 muted.
    snapshot.playback.mutedChannelsMask = 0b0110;
    snapshot.playback.soloedChannelsMask = 0b0011;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.isChannelSilent(0));
    QVERIFY(client.isChannelSilent(1));
    QVERIFY(client.isChannelSilent(2));
    QVERIFY(client.isChannelSilent(3));

    snapshot.playback.soloedChannelsMask = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(!client.isChannelSilent(0));
    QVERIFY(client.isChannelSilent(1));
    QVERIFY(client.isChannelSilent(2));
    QVERIFY(!client.isChannelSilent(3));
}

void BridgeClientTest::soloedChannelsKeepEveryBitOfTheMask()
{
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.playback.present = true;
    snapshot.playback.state = 1;
    snapshot.playback.currentPath = QStringLiteral("/fixture/surround.wav");
    QVERIFY(client.processBinarySnapshot(snapshot));
    client.m_pollPlaybackChanged = false;

    const quint64 mask = (quint64{1} << 63) | (quint64{1} << 9) | 0b101;
    snapshot.playback.soloedChannelsMask = mask;
    QVERIFY(client.processBinarySnapshot(snapshot));
    // The panes follow playbackChanged, which the next poll emits.
    QVERIFY(client.m_pollPlaybackChanged);
    QCOMPARE(client.soloedChannelsMask(), mask);
    const QList<bool> soloed = client.property("soloedChannels").value<QList<bool>>();
    QCOMPARE(soloed.size(), 64);
    for (int channel = 0; channel < 64; ++channel) {
        QCOMPARE(soloed.at(channel), ((mask >> channel) & 1U) != 0);
    }

    snapshot.playback.soloedChannelsMask = 0;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.soloedChannelsMask(), quint64(0));
    QVERIFY(!client.property("soloedChannels").value<QList<bool>>().contains(true));
}

void BridgeClientTest::channelLevelCommandsCarryTheSourceToken()
{
    BridgeClient client;
    isolateBridgeClient(client);
    QList<QByteArray> commands;
    client.m_sendCommandOverride = [&](const QByteArray &packet) {
        commands.append(packet);
        return true;
    };
    client.setChannelLevel(0, 5);
    QVERIFY(commands.isEmpty());
    auto snapshot = playbackSnapshot(QStringLiteral("/fixtures/levels.wav"), 0.0, 7);
    client.processBinarySnapshot(snapshot);
    commands.clear();
    client.setChannelLevel(64, 1);
    client.setChannelLevel(0, 122);
    client.setChannelLevel(63, 121);
    client.resetChannelLevels();
    QCOMPARE(commands, (QList<QByteArray>{
        QByteArray::fromHex("63000a00000007000000000000003f79"),
        QByteArray::fromHex("6400080000000700000000000000")}));
    QSignalSpy changed(&client, &BridgeClient::channelLevelsChanged);
    snapshot.playback.channelLevels = {0, 12};
    client.processBinarySnapshot(snapshot);
    QCOMPARE(client.channelLevels(), (QList<int>{0, 12}));
    snapshot.playback.channelLevels.clear();
    client.processBinarySnapshot(snapshot);
    QVERIFY(client.channelLevels().isEmpty());
    QCOMPARE(changed.count(), 2);

    commands.clear();
    client.setChannelPan(0, -100);
    QVERIFY(commands.isEmpty());
    QSignalSpy pans(&client, &BridgeClient::channelPansChanged);
    snapshot.playback.panChannels = 10;
    client.processBinarySnapshot(snapshot);
    client.setChannelPan(10, -100);
    client.setChannelPan(0, 101);
    client.setChannelPan(9, -100);
    client.resetChannelPans();
    QCOMPARE(commands, (QList<QByteArray>{
        QByteArray::fromHex("66000a0000000700000000000000099c"),
        QByteArray::fromHex("6700080000000700000000000000")}));
    snapshot.playback.channelPans = {-100, 100};
    client.processBinarySnapshot(snapshot);
    QCOMPARE(client.channelPans(), (QList<int>{-100, 100}));
    QCOMPARE(pans.count(), 2);
}

void BridgeClientTest::testSoloChannelCommandEncoding()
{
    // Verify that CmdSoloChannel encodes as command ID 54 + 1-byte channel index,
    // using the same encodeCommandU8 helper as CmdToggleChannelMute.
    QByteArray cmd = BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSoloChannel, 3);
    // Format: u16 cmd_id (LE) + u32 payload_len (LE) + u8 channel
    QCOMPARE(cmd.size(), 7);
    quint16 cmdId = qFromLittleEndian<quint16>(cmd.constData());
    quint32 payloadLen = qFromLittleEndian<quint32>(cmd.constData() + 2);
    quint8 channel = static_cast<quint8>(cmd.at(6));
    QCOMPARE(cmdId, quint16(BinaryBridgeCodec::CmdSoloChannel));
    QCOMPARE(payloadLen, quint32(1));
    QCOMPARE(channel, quint8(3));
}

void BridgeClientTest::testSoloedChannelsDecoding_data()
{
    QTest::addColumn<quint64>("soloedMask");
    QTest::newRow("several") << ((quint64{1} << 63) | (quint64{1} << 9) | 0b1000);
    QTest::newRow("none") << quint64(0);
}

void BridgeClientTest::testSoloedChannelsDecoding()
{
    QFETCH(quint64, soloedMask);
    QByteArray payload;
    auto appendLe = [&payload](auto value) {
        const auto le = qToLittleEndian(value);
        payload.append(reinterpret_cast<const char *>(&le), sizeof(le));
    };

    appendLe(quint8(1));          // state = Playing
    appendLe(double(5.0));        // position
    appendLe(double(100.0));      // duration
    appendLe(float(0.8f));        // volume
    appendLe(quint8(0));          // repeat mode
    appendLe(quint8(0));          // shuffle
    appendLe(qint32(0));          // currentQueueIndex
    QByteArray pathUtf8 = QStringLiteral("/test.flac").toUtf8();
    appendLe(quint32(pathUtf8.size()));
    payload.append(pathUtf8);
    appendLe(quint64(0));         // mutedChannelsMask
    appendLe(soloedMask);

    QByteArray packet;
    QDataStream ps(&packet, QIODevice::WriteOnly);
    ps.setByteOrder(QDataStream::LittleEndian);
    ps << quint32(0xFE550001u);
    quint32 totalLen = 12 + 4 + payload.size();
    ps << quint32(totalLen);
    ps << quint16(BinaryBridgeCodec::SectionPlayback);
    ps << quint16(0);
    ps << quint32(payload.size());
    packet.append(payload);

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.playback.soloedChannelsMask, soloedMask);
}

void BridgeClientTest::testPlaybackTrackTokenDecoding()
{
    QByteArray payload;
    auto appendLe = [&payload](auto value) {
        const auto le = qToLittleEndian(value);
        payload.append(reinterpret_cast<const char *>(&le), sizeof(le));
    };

    appendLe(quint8(1));
    appendLe(double(5.0));
    appendLe(double(100.0));
    appendLe(float(0.8f));
    appendLe(quint8(1));
    appendLe(quint8(0));
    appendLe(qint32(0));
    QByteArray pathUtf8 = QStringLiteral("/test.flac").toUtf8();
    appendLe(quint32(pathUtf8.size()));
    payload.append(pathUtf8);
    appendLe(quint64(0));
    appendLe(quint64(0));
    appendLe(quint64(0xFFFF'FFFF'0000'0007ULL)); // trackToken

    auto decode = [](const QByteArray &body, BinaryBridgeCodec::DecodedSnapshot *decoded) {
        QByteArray packet;
        QDataStream ps(&packet, QIODevice::WriteOnly);
        ps.setByteOrder(QDataStream::LittleEndian);
        ps << quint32(0xFE550001u);
        ps << quint32(12 + 4 + body.size());
        ps << quint16(BinaryBridgeCodec::SectionPlayback);
        ps << quint16(0);
        ps << quint32(body.size());
        packet.append(body);
        QString error;
        return BinaryBridgeCodec::decodeSnapshotPacket(packet, decoded, &error);
    };

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QVERIFY(decode(payload, &decoded));
    QCOMPARE(decoded.playback.trackToken, quint64(0xFFFF'FFFF'0000'0007ULL));
    QCOMPARE(decoded.playback.soloedChannelsMask, quint64(0));
    QCOMPARE(decoded.playback.seekSerial, quint64(0));
    QCOMPARE(decoded.playback.seekLandedSerial, quint64(0));

    BinaryBridgeCodec::DecodedSnapshot truncated;
    QVERIFY(!decode(payload.left(payload.size() - 3), &truncated));

    // The seek serials follow the track token.
    appendLe(quint64(0xFFFF'FFFF'0000'0009ULL));
    appendLe(quint64(0xFFFF'FFFF'0000'0008ULL));
    BinaryBridgeCodec::DecodedSnapshot withSeeks;
    QVERIFY(decode(payload, &withSeeks));
    QCOMPARE(withSeeks.playback.trackToken, quint64(0xFFFF'FFFF'0000'0007ULL));
    QCOMPARE(withSeeks.playback.seekSerial, quint64(0xFFFF'FFFF'0000'0009ULL));
    QCOMPARE(withSeeks.playback.seekLandedSerial, quint64(0xFFFF'FFFF'0000'0008ULL));
    QVERIFY(!decode(payload.left(payload.size() - 8), &truncated));
    QCOMPARE(withSeeks.playback.positionSampledAtNs, qint64(0));
    QVERIFY(!withSeeks.playback.positionAdvancing);

    // The position sample's time stamp and whether it advances end the
    // section, as the Rust encoder writes them.
    appendLe(quint64(123'456'789'012ULL));
    appendLe(quint8(1));
    BinaryBridgeCodec::DecodedSnapshot withSample;
    QVERIFY(decode(payload, &withSample));
    QCOMPARE(withSample.playback.positionSeconds, 5.0);
    QCOMPARE(withSample.playback.positionSampledAtNs, qint64(123'456'789'012LL));
    QVERIFY(withSample.playback.positionAdvancing);
    QVERIFY(!decode(payload.left(payload.size() - 1), &truncated));
    QCOMPARE(withSample.playback.playSerial, quint64(0));

    // The play serial ends the section.
    appendLe(quint64(0xFFFF'FFFF'0000'000AULL));
    BinaryBridgeCodec::DecodedSnapshot withPlaySerial;
    QVERIFY(decode(payload, &withPlaySerial));
    QCOMPARE(withPlaySerial.playback.playSerial, quint64(0xFFFF'FFFF'0000'000AULL));
    QVERIFY(withPlaySerial.playback.positionAdvancing);
    QVERIFY(!decode(payload.left(payload.size() - 3), &truncated));
    QCOMPARE(withPlaySerial.playback.replayGainSource, int(BinaryBridgeCodec::ReplayGainSourceNone));

    // The applied ReplayGain ends the section: how it was chosen, the tag's
    // gain, the preamp and what plays, whether the peak lowered it, the gain
    // Auto mode chose, and the track it applies to.
    const QByteArray withoutGain = payload;
    appendLe(quint8(BinaryBridgeCodec::ReplayGainSourceTrackWithoutAlbum));
    appendLe(float(-6.4f));
    appendLe(float(1.5f));
    appendLe(float(-4.9f));
    appendLe(quint8(1));
    appendLe(quint8(BinaryBridgeCodec::ReplayGainChoiceAlbum));
    appendLe(quint64(0xFFFF'FFFF'0000'0007ULL));
    BinaryBridgeCodec::DecodedSnapshot withGain;
    QVERIFY(decode(payload, &withGain));
    QCOMPARE(withGain.playback.replayGainSource, int(BinaryBridgeCodec::ReplayGainSourceTrackWithoutAlbum));
    QCOMPARE(withGain.playback.replayGainDb, -6.4f);
    QCOMPARE(withGain.playback.replayGainPreampDb, 1.5f);
    QCOMPARE(withGain.playback.replayGainAppliedDb, -4.9f);
    QVERIFY(withGain.playback.replayGainPeakLimited);
    QCOMPARE(withGain.playback.replayGainAuto, int(BinaryBridgeCodec::ReplayGainChoiceAlbum));
    QCOMPARE(withGain.playback.replayGainTrackToken, quint64(0xFFFF'FFFF'0000'0007ULL));
    QVERIFY(!decode(payload.left(payload.size() - 1), &truncated));
    QByteArray unknownSource = payload;
    unknownSource[withoutGain.size()] = char(BinaryBridgeCodec::ReplayGainSourceLast + 1);
    QVERIFY(!decode(unknownSource, &truncated));
    QByteArray unknownLimit = payload;
    unknownLimit[withoutGain.size() + 13] = char(2);
    QVERIFY(!decode(unknownLimit, &truncated));
    for (const quint8 choice : {quint8(BinaryBridgeCodec::ReplayGainChoiceNone),
             quint8(BinaryBridgeCodec::ReplayGainChoiceTrack)}) {
        QByteArray chosen = payload;
        chosen[withoutGain.size() + 14] = char(choice);
        BinaryBridgeCodec::DecodedSnapshot decodedChoice;
        QVERIFY(decode(chosen, &decodedChoice));
        QCOMPARE(decodedChoice.playback.replayGainAuto, int(choice));
    }
    QByteArray unknownChoice = payload;
    unknownChoice[withoutGain.size() + 14] = char(BinaryBridgeCodec::ReplayGainChoiceLast + 1);
    QVERIFY(!decode(unknownChoice, &truncated));
    QVERIFY(!withGain.playback.stopAfterCurrent);
    BinaryBridgeCodec::DecodedSnapshot armed;
    QVERIFY(!decode(payload + QByteArray(1, char(2)), &truncated));
    appendLe(quint8(1));
    QVERIFY(decode(payload, &armed));
    QVERIFY(armed.playback.stopAfterCurrent);
    QVERIFY(!decode(payload + QByteArray(1, '\0'), &truncated));
    appendLe(quint32(2)); // selected audio track precedes the optional scrub fields
    appendLe(quint64(9));
    QVERIFY(!decode(payload, &truncated));
    const auto scrubTail = payload.size();
    for (double rate : {-1.0, -0.2, 0.0, 1.0, 1.01, std::numeric_limits<double>::quiet_NaN()}) {
        payload.resize(scrubTail);
        appendLe(rate);
        BinaryBridgeCodec::DecodedSnapshot scrub;
        if (std::abs(rate) <= 1.0) {
            QVERIFY(decode(payload, &scrub));
            QCOMPARE(scrub.playback.audioTrack, quint32(2));
            QCOMPARE(scrub.playback.scrubId, quint64(9));
            QCOMPARE(scrub.playback.scrubRate, rate);
            BinaryBridgeCodec::DecodedSnapshot mix;
            QVERIFY(decode(payload + QByteArray::fromHex("03000c79"), &mix));
            QCOMPARE(mix.playback.channelLevels, (QList<int>{0, 12, 121}));
            QVERIFY(!decode(payload + QByteArray::fromHex("03000c"), &mix));
            QVERIFY(!decode(payload + QByteArray::fromHex("017a"), &mix));
            QVERIFY(decode(payload + QByteArray::fromHex("0001"), &mix));
            QVERIFY(mix.playback.automaticMoggLayout);
            QVERIFY(mix.playback.channelLevels.isEmpty());
            QVERIFY(decode(payload + QByteArray::fromHex("010c01"), &mix));
            QCOMPARE(mix.playback.channelLevels, (QList<int>{12}));
            QVERIFY(mix.playback.automaticMoggLayout);
            QVERIFY(!decode(payload + QByteArray::fromHex("0002"), &mix));
            QVERIFY(decode(payload + QByteArray::fromHex("00000a029c64"), &mix));
            QCOMPARE(mix.playback.panChannels, 10);
            QCOMPARE(mix.playback.channelPans, (QList<int>{-100, 100}));
            QVERIFY(decode(payload + QByteArray::fromHex("0001000164"), &mix));
            QVERIFY(mix.playback.automaticMoggLayout);
            QCOMPARE(mix.playback.panChannels, 0);
            QVERIFY(!decode(payload + QByteArray::fromHex("00000a0264"), &mix));
            QVERIFY(!decode(payload + QByteArray::fromHex("00000a0165"), &mix));
            QVERIFY(!decode(payload + QByteArray::fromHex("00004100"), &mix));
        } else {
            QVERIFY(!decode(payload, &scrub));
        }
    }
    payload = withoutGain;

    payload.chop(8);
    payload[payload.size() - 1] = char(2);
    QVERIFY(!decode(payload, &truncated));
}

void BridgeClientTest::testChannelButtonsVisibilityDecoding()
{
    // Build a minimal settings section with channelButtonsVisibility = 2.
    // Encoding order: volume(f32) + fft_size(u32) + view_mode(u8)
    // + db_range(f32) + log_scale(u8) + show_fps(u8)
    // + library_sort_mode(i32) + system_media_controls(u8)
    // + viewer_fullscreen(u8) + display_mode(u8)
    // + crosshair(u8) + scale(u8) + channel_buttons_visibility(u8)
    QByteArray payload;
    auto appendLe = [&payload](auto value) {
        const auto le = qToLittleEndian(value);
        payload.append(reinterpret_cast<const char *>(&le), sizeof(le));
    };

    appendLe(float(0.75f));      // volume
    appendLe(quint32(4096));     // fft_size
    payload.append(char(0));     // view_mode (downmix)
    appendLe(float(132.0f));     // db_range
    payload.append(char(0));     // log_scale
    payload.append(char(0));     // show_fps
    appendLe(qint32(0));         // library_sort_mode
    payload.append(char(1));     // system_media_controls
    payload.append(char(0));     // viewer_fullscreen
    payload.append(char(0));     // display_mode
    payload.append(char(0));     // crosshair
    payload.append(char(0));     // scale
    payload.append(char(2));     // channel_buttons_visibility = 2

    QByteArray packet;
    QDataStream ps(&packet, QIODevice::WriteOnly);
    ps.setByteOrder(QDataStream::LittleEndian);
    ps << quint32(0xFE550001u);
    quint32 totalLen = 12 + 4 + payload.size();
    ps << quint32(totalLen);
    ps << quint16(BinaryBridgeCodec::SectionSettings);
    ps << quint16(0);
    ps << quint32(payload.size());
    packet.append(payload);

    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.settings.channelButtonsVisibility, 2);
    QCOMPARE(decoded.settings.preventDisplaySleepInFullscreen, true);
    // Without the field, the default the Rust settings have.
    QCOMPARE(decoded.settings.showLevelMeter, false);
    QCOMPARE(decoded.settings.showFullscreenTitleStrip, false);
    QCOMPARE(decoded.settings.stretchShortTracks, true);
}

// A volume set outside the app, such as with Plasma's per-app slider, comes
// as the volume setting: the slider and MPRIS show it.
void BridgeClientTest::volumeTheBackendSendsReachesTheSliderAndMpris() {
    BridgeClient client;
    isolateBridgeClient(client);
    // Not registered on the bus: the test reads its properties.
    MprisController mpris(&client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.systemMediaControlsEnabled = false;
    snapshot.settings.volume = 0.66f;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollSnapshotChanged);
    QCOMPARE(client.volume(), double(0.66f));
    QCOMPARE(mpris.volume(), double(0.66f));

    // A mute there shows as the volume 0.
    client.m_pollSnapshotChanged = false;
    snapshot.settings.volume = 0.0f;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollSnapshotChanged);
    QCOMPARE(client.volume(), 0.0);
    QCOMPARE(mpris.volume(), 0.0);
}

namespace {

template <typename T>
void appendLittleEndian(QByteArray &out, T value) {
    char bytes[sizeof(T)];
    qToLittleEndian<T>(value, bytes);
    out.append(bytes, sizeof(T));
}

void appendUtf8(QByteArray &out, const QString &text) {
    const QByteArray utf8 = text.toUtf8();
    appendLittleEndian<quint32>(out, quint32(utf8.size()));
    out.append(utf8);
}

// A library tree frame as encode_library_tree_frame in
// src/frontend_bridge/ffi.rs lays it out.
QByteArray libraryTreeFrame(const BinaryBridgeCodec::DecodedLibraryView &view, const QByteArray &rows) {
    QByteArray frame;
    appendLittleEndian<quint16>(frame, quint16(view.expandedKeys.size()));
    for (const QString &key : view.expandedKeys) {
        appendUtf8(frame, key);
    }
    appendUtf8(frame, view.selectionKey);
    appendUtf8(frame, view.anchorKey);
    appendLittleEndian<float>(frame, float(view.anchorOffset));
    appendLittleEndian<quint32>(frame, view.revealGeneration);
    frame.append(rows);
    return frame;
}

} // namespace

// The library pane reads the sections open in a tree, and the saved place,
// as the tree reaches it: they come in the tree's own frame (#990).
void BridgeClientTest::aLibraryTreeComesWithItsViewState() {
    BinaryBridgeCodec::DecodedLibraryView view;
    view.expandedKeys = QStringList{QStringLiteral("artist|/music|Artist"),
                                    QStringLiteral("album|/music|Artist|Album")};
    view.selectionKey = QStringLiteral("album|/music|Artist|Album");
    view.anchorKey = QStringLiteral("artist|/music|Artist");
    view.anchorOffset = -5.5;
    const QByteArray rows = QByteArrayLiteral("\x01\x02\x03");
    const QByteArray frame = libraryTreeFrame(view, rows);

    BinaryBridgeCodec::DecodedLibraryTree tree;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeLibraryTreeFrame(frame, &tree, &error), qPrintable(error));
    QVERIFY(tree.view.present);
    QCOMPARE(tree.view.expandedKeys, view.expandedKeys);
    QCOMPARE(tree.view.selectionKey, view.selectionKey);
    QCOMPARE(tree.view.anchorKey, view.anchorKey);
    QCOMPARE(tree.view.anchorOffset, -5.5);
    QCOMPARE(tree.view.revealGeneration, quint32(0));
    QCOMPARE(tree.rows, rows);
    // A frame cut short in its view state is refused.
    BinaryBridgeCodec::DecodedLibraryTree truncated;
    QVERIFY(!BinaryBridgeCodec::decodeLibraryTreeFrame(frame.left(frame.size() - rows.size() - 1),
                                                      &truncated, &error));
    QVERIFY(!truncated.view.present);

    BridgeClient client;
    isolateBridgeClient(client);
    QCOMPARE(client.libraryViewStateAvailable(), false);
    QStringList order;
    connect(&client, &BridgeClient::libraryRevealRequested, &client,
            [&](const QStringList &, const QString &selectionKey) {
                order.push_back(QStringLiteral("reveal ") + selectionKey);
            });
    connect(&client, &BridgeClient::libraryTreeFrameReceived, &client,
            [&](int version, const QByteArray &treeBytes) {
                QCOMPARE(treeBytes, rows);
                // The pane applies the tree with the view state it came with.
                QVERIFY(client.libraryViewStateAvailable());
                order.push_back(QStringLiteral("tree %1 %2 %3")
                                    .arg(version)
                                    .arg(client.libraryExpandedKeys().join(QLatin1Char(',')),
                                         client.libraryViewAnchorKey()));
                QCOMPARE(client.libraryViewSelectionKey(), view.selectionKey);
                QCOMPARE(client.libraryViewAnchorOffset(), -5.5);
            });
    client.receiveLibraryTreeFrame(1, tree.rows, tree.view);
    QCOMPARE(order, (QStringList{
        QStringLiteral("tree 1 artist|/music|Artist,album|/music|Artist|Album artist|/music|Artist")}));
    order.clear();

    // Show in Library asks for its row once the tree that has it is being
    // applied, once for each time the backend revealed one: asked before,
    // on the tree before it, as an empty one at startup, it ended there.
    view.expandedKeys = QStringList{QStringLiteral("artist|/music|Other")};
    view.selectionKey = QStringLiteral("track|/music/Other/01.flac");
    view.anchorKey = view.selectionKey;
    view.revealGeneration = 1;
    QVERIFY2(BinaryBridgeCodec::decodeLibraryTreeFrame(libraryTreeFrame(view, rows), &tree, &error),
             qPrintable(error));
    client.receiveLibraryTreeFrame(2, tree.rows, tree.view);
    client.receiveLibraryTreeFrame(3, tree.rows, tree.view);
    QCOMPARE(order, (QStringList{QStringLiteral("tree 2 artist|/music|Other track|/music/Other/01.flac"),
                                 QStringLiteral("reveal track|/music/Other/01.flac"),
                                 QStringLiteral("tree 3 artist|/music|Other track|/music/Other/01.flac")}));
}

// With the backend: the library view saved at the last close comes with
// the first tree, also when the window, busy starting, takes the tree only
// after more snapshots came, which the bridge merges into one. The
// snapshot the tree came with carried the view, and the merge lost it: the
// pane showed every section closed, and the first one the user opened
// brought them back, and the saved place with them (#990).
void BridgeClientTest::theSavedLibraryViewComesWithTheFirstTree() {
    const QDir configDir(
        QDir(qEnvironmentVariable("XDG_CONFIG_HOME")).filePath(QStringLiteral("ferrous")));
    QVERIFY(configDir.mkpath(QStringLiteral(".")));
    QFile session(configDir.filePath(QStringLiteral("session.json")));
    QVERIFY(session.open(QIODevice::WriteOnly));
    session.write(R"({"queue": [],
        "library_expanded_keys": ["album|/music|Artist|Album", "artist|/music|Artist"],
        "library_view_selection_key": "album|/music|Artist|Album",
        "library_view_anchor_key": "artist|/music|Artist",
        "library_view_anchor_offset": 4.0})");
    session.close();

    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    QStringList trees;
    connect(&client, &BridgeClient::libraryTreeFrameReceived, &client, [&](int, const QByteArray &) {
        trees.push_back(QStringLiteral("%1 %2 %3 %4 %5")
                            .arg(client.libraryViewStateAvailable() ? 1 : 0)
                            .arg(client.libraryExpandedKeys().join(QLatin1Char(',')),
                                 client.libraryViewSelectionKey(), client.libraryViewAnchorKey())
                            .arg(client.libraryViewAnchorOffset()));
    });
    // The window takes nothing while it starts: the backend sends its first
    // tree, and snapshots after it, which a setting it is sent adds to.
    QTest::qSleep(1000);
    client.setDbRange(120.0);
    QTest::qSleep(300);
    QTRY_VERIFY(!trees.isEmpty());
    QCOMPARE(trees.first(),
             QStringLiteral("1 album|/music|Artist|Album,artist|/music|Artist "
                            "album|/music|Artist|Album artist|/music|Artist 4"));
}

void BridgeClientTest::libraryChangesNotifyOnlyLibraryProperties() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    snapshot.library.scanInProgress = true;
    snapshot.library.filesDiscovered = 100;
    snapshot.library.filesProcessed = 10;
    snapshot.library.filesTotal = 120;

    // Scan progress: only the scan's properties are notified.
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollLibraryScanChanged);
    QVERIFY(!client.m_pollLibraryChanged);
    QVERIFY(!client.m_pollSnapshotChanged);

    // New tracks: the library's properties, not the rest of the snapshot.
    client.m_pollLibraryScanChanged = false;
    snapshot.library.trackCount = 5;
    snapshot.library.artistCount = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollLibraryChanged);
    QVERIFY(!client.m_pollLibraryScanChanged);
    QVERIFY(!client.m_pollSnapshotChanged);

    QSignalSpy library(&client, &BridgeClient::libraryChanged);
    QSignalSpy scan(&client, &BridgeClient::libraryScanChanged);
    QSignalSpy other(&client, &BridgeClient::snapshotChanged);
    client.scheduleLibraryScanChanged();
    QTRY_COMPARE(scan.count(), 1);
    QCOMPARE(library.count(), 0);
    QCOMPARE(other.count(), 0);
    client.scheduleLibraryChanged();
    QTRY_COMPARE(library.count(), 1);
    QCOMPARE(other.count(), 0);
    QCOMPARE(client.libraryTrackCount(), 5);
    QCOMPARE(client.libraryScanProcessed(), 10);
    QCOMPARE(client.libraryScanTotal(), 120);

    // A scan that cannot tell its total.
    client.m_pollLibraryScanChanged = false;
    snapshot.library.filesTotal = -1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.m_pollLibraryScanChanged);
    QCOMPARE(client.libraryScanTotal(), -1);
}

// The backend starts with an empty library and sends it before the library
// worker has read the database: no roots then is not a first run, and the
// client says so until a snapshot says the library is loaded (#373: the
// first-run prompt and "No folders" flashed at startup).
void BridgeClientTest::libraryLoadedFollowsTheBackend() {
    BridgeClient client;
    isolateBridgeClient(client);
    QVERIFY(!client.libraryLoaded());
    QCOMPARE(client.property("libraryLoaded").toBool(), false);

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    snapshot.library.loaded = false;
    client.processBinarySnapshot(snapshot);
    QVERIFY(!client.libraryLoaded());
    QCOMPARE(client.libraryRootCount(), 0);
    QVERIFY(!client.m_pollLibraryChanged);

    // The worker's library, with a folder: both at once, in one notification.
    snapshot.library.loaded = true;
    snapshot.library.rootCount = 1;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QVERIFY(client.libraryLoaded());
    QCOMPARE(client.libraryRootCount(), 1);
    QVERIFY(client.m_pollLibraryChanged);

    // A snapshot without the library section keeps it.
    client.m_pollLibraryChanged = false;
    BinaryBridgeCodec::DecodedSnapshot other;
    client.processBinarySnapshot(other);
    QVERIFY(client.libraryLoaded());
    QVERIFY(!client.m_pollLibraryChanged);

    // A new install's library, empty but loaded, is told too.
    BridgeClient fresh;
    isolateBridgeClient(fresh);
    snapshot.library.rootCount = 0;
    QVERIFY(fresh.processBinarySnapshot(snapshot));
    QVERIFY(fresh.libraryLoaded());
    QVERIFY(fresh.m_pollLibraryChanged);
    QSignalSpy library(&fresh, &BridgeClient::libraryChanged);
    fresh.scheduleLibraryChanged();
    QTRY_COMPARE(library.count(), 1);
}

// The file manager's name that xdg-mime finds would change the name guessed
// from $XDG_CURRENT_DESKTOP after a test's client starts, and notify
// snapshotChanged while the test counts it; main() sets no detector.
void BridgeClientTest::testBinariesSetNoFileBrowserNameDetector() {
    QVERIFY(BridgeClient::s_fileBrowserNameDetector == nullptr);
}

void BridgeClientTest::detectedFileBrowserNameNotifiesOnlyWhenItChanges() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_fileBrowserName = QStringLiteral("File Manager");
    QSignalSpy changed(&client, &BridgeClient::snapshotChanged);

    client.applyDetectedFileBrowserName(QStringLiteral("  Dolphin\n"));
    QCOMPARE(client.fileBrowserName(), QStringLiteral("Dolphin"));
    QTRY_COMPARE(changed.count(), 1);

    // The same name, or none, changes nothing.
    client.applyDetectedFileBrowserName(QStringLiteral("Dolphin"));
    client.applyDetectedFileBrowserName(QStringLiteral(" "));
    QVERIFY(!client.m_snapshotChangedPending);
    QVERIFY(!client.m_snapshotNotifyTimer.isActive());
    QCOMPARE(client.fileBrowserName(), QStringLiteral("Dolphin"));
    QCOMPARE(changed.count(), 1);
}

void BridgeClientTest::aDetectedFileBrowserNameIsNeverMarkup_data() {
    QTest::addColumn<QString>("detected");
    QTest::addColumn<QString>("used");
    const QString guessed = QStringLiteral("File Manager");
    QTest::newRow("tag") << QStringLiteral("<b>Files</b>") << guessed;
    QTest::newRow("tag behind a mnemonic") << QStringLiteral("&<b>Files") << guessed;
    QTest::newRow("ampersand") << QStringLiteral("Files&Folders") << QStringLiteral("Files&Folders");
}

void BridgeClientTest::aDetectedFileBrowserNameIsNeverMarkup() {
    QFETCH(QString, detected);
    QFETCH(QString, used);
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_fileBrowserName = QStringLiteral("File Manager");
    client.applyDetectedFileBrowserName(detected);
    QCOMPARE(client.fileBrowserName(), used);
}

namespace {

QString testFileBrowserName() {
    return QStringLiteral("Ferrous Test Files");
}

// Sets the detector of clients made while it lives, then the one before.
class ScopedFileBrowserNameDetector {
public:
    explicit ScopedFileBrowserNameDetector(BridgeClient::FileBrowserNameDetector detector)
        : m_previous(BridgeClient::s_fileBrowserNameDetector) {
        BridgeClient::setFileBrowserNameDetector(detector);
    }
    ~ScopedFileBrowserNameDetector() { BridgeClient::setFileBrowserNameDetector(m_previous); }
    ScopedFileBrowserNameDetector(const ScopedFileBrowserNameDetector &) = delete;
    ScopedFileBrowserNameDetector &operator=(const ScopedFileBrowserNameDetector &) = delete;

private:
    BridgeClient::FileBrowserNameDetector m_previous;
};

} // namespace

void BridgeClientTest::clientsFindTheFileBrowserNameWithTheDetectorSet() {
    const ScopedFileBrowserNameDetector detector(&testFileBrowserName);
    BridgeClient client;
    // The guess, until the detector's name arrives in the event loop.
    QCOMPARE(client.fileBrowserName(), BridgeClient::detectFileBrowserNameHeuristic());
    QSignalSpy changed(&client, &BridgeClient::snapshotChanged);
    isolateBridgeClient(client);

    QTRY_COMPARE(client.fileBrowserName(), testFileBrowserName());
    QTRY_VERIFY(changed.count() >= 1);
}

void BridgeClientTest::libraryWatchingDecodesFromBinaryPayload() {
    QByteArray bytes;
    const auto append = [&bytes](auto value) {
        const auto le = qToLittleEndian(value);
        bytes.append(reinterpret_cast<const char *>(&le), sizeof(le));
    };
    const auto text = [&bytes, &append](const QString &value) {
        const QByteArray utf8 = value.toUtf8();
        append(quint32(utf8.size()));
        bytes.append(utf8);
    };
    const auto section = [&bytes](quint16 mask) {
        QByteArray packet;
        const auto le = [&packet](auto value) {
            const auto v = qToLittleEndian(value);
            packet.append(reinterpret_cast<const char *>(&v), sizeof(v));
        };
        le(quint32(0xFE550001u));
        le(quint32(12 + 4 + bytes.size()));
        le(mask);
        le(quint16(0));
        le(quint32(bytes.size()));
        packet.append(bytes);
        return packet;
    };

    // The library meta section as Rust encodes it: path, name, the reason
    // a root is not watched, whether that is expected, its scan problem, and
    // its track count, per root.
    for (quint32 value : {2u, 0u, 0u, 0u}) append(value); // roots, tracks, artists, albums
    append(quint8(0));                                       // scan in progress
    append(qint32(0));                                       // sort mode
    text(QString());                                         // last error
    for (quint32 value : {0u, 0u, 3u, 2u}) append(value);    // scan progress
    append(float(0.0f));
    append(float(-1.0f));
    append(quint8(1));                                       // files to scan known
    append(quint32(40));                                     // files to scan
    append(quint8(1));                                       // library loaded
    append(quint16(2));
    text(QStringLiteral("/music"));
    text(QStringLiteral("Music"));
    text(QString());
    append(quint8(0));
    text(QStringLiteral("could not read 1 folder"));
    append(quint32(1234));
    text(QStringLiteral("/nas"));
    text(QString());
    text(QStringLiteral("it is on nfs4"));
    append(quint8(1));
    text(QString());
    append(quint32(0));
    BinaryBridgeCodec::DecodedSnapshot decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionLibraryMeta),
                                                     &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.library.rootEntries.size(), 2);
    QCOMPARE(decoded.library.rootEntries[0].name, QStringLiteral("Music"));
    QVERIFY(decoded.library.rootEntries[0].unwatchedReason.isEmpty());
    QVERIFY(!decoded.library.rootEntries[0].unwatchedExpected);
    QCOMPARE(decoded.library.rootEntries[1].path, QStringLiteral("/nas"));
    QCOMPARE(decoded.library.rootEntries[1].unwatchedReason, QStringLiteral("it is on nfs4"));
    QVERIFY(decoded.library.rootEntries[1].unwatchedExpected);
    QCOMPARE(decoded.library.rootEntries[0].scanProblem, QStringLiteral("could not read 1 folder"));
    QVERIFY(decoded.library.rootEntries[1].scanProblem.isEmpty());
    QCOMPARE(decoded.library.rootEntries[0].trackCount, 1234);
    QCOMPARE(decoded.library.rootEntries[1].trackCount, 0);
    QCOMPARE(decoded.library.filesDiscovered, 3);
    QCOMPARE(decoded.library.filesProcessed, 2);
    QCOMPARE(decoded.library.filesTotal, 40);
    QVERIFY(decoded.library.loaded);
    // The backend's empty start, before the library worker's library: the
    // flag follows the files to scan.
    constexpr qsizetype loadedOffset = 4 * 4 + 1 + 4 + 4 + 4 * 4 + 4 + 4 + 1 + 4;
    QCOMPARE(bytes.at(loadedOffset), char(1));
    bytes[loadedOffset] = char(0);
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionLibraryMeta),
                                                     &decoded, &error),
             qPrintable(error));
    QVERIFY(!decoded.library.loaded);
    bytes[loadedOffset] = char(2);
    decoded = {};
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionLibraryMeta),
                                                     &decoded, &error));
    bytes[loadedOffset] = char(1);
    // A scan that cannot tell its total, as the first scan of a folder.
    // The flag follows the counts, the error, the progress and the rate.
    constexpr qsizetype totalKnownOffset = 4 * 4 + 1 + 4 + 4 + 4 * 4 + 4 + 4;
    QCOMPARE(bytes.at(totalKnownOffset), char(1));
    bytes[totalKnownOffset] = char(0);
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionLibraryMeta),
                                                     &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.library.filesTotal, -1);
    bytes[totalKnownOffset] = char(2);
    decoded = {};
    QVERIFY(!BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionLibraryMeta),
                                                     &decoded, &error));

    // The settings section ends with library watching, and older payloads
    // without it default on.
    bytes.clear();
    append(float(1.0f));
    append(quint32(8192));
    append(quint8(0));
    append(float(132.0f));
    append(quint8(0));
    append(quint8(0));
    append(qint32(0));
    for (int field = 0; field < 9; ++field) append(quint8(1));
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionSettings),
                                                     &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.settings.libraryWatchEnabled, true);
    append(quint8(0));
    decoded = {};
    QVERIFY2(BinaryBridgeCodec::decodeSnapshotPacket(section(BinaryBridgeCodec::SectionSettings),
                                                     &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.settings.libraryWatchEnabled, false);
    QCOMPARE(decoded.settings.showLevelMeter, true);

    QCOMPARE(BinaryBridgeCodec::encodeCommandU8(BinaryBridgeCodec::CmdSetLibraryWatchEnabled, 1),
             QByteArray::fromHex("43000100000001"));
}

void BridgeClientTest::libraryScanErrorsAreReportedAsLibraryErrors() {
    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    snapshot.library.lastError = QStringLiteral("could not read 1 folder or file in '/music'");

    client.processBinarySnapshot(snapshot);
    QCOMPARE(errors.count(), 1);
    // The category says where it came from; the message has no prefix.
    QCOMPARE(errors[0][0].toString(), snapshot.library.lastError);
    QCOMPARE(errors[0][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryLibrary));
    QCOMPARE(errors[0][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityError));

    // The same error again is not told again.
    client.processBinarySnapshot(snapshot);
    QCOMPARE(errors.count(), 1);
}

void BridgeClientTest::unwatchedLibraryRootsAreShownAndReportedOnce() {
    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.settings.present = true;
    snapshot.settings.libraryWatchEnabled = false;
    snapshot.library.present = true;
    BinaryBridgeCodec::DecodedLibraryRoot watched;
    watched.path = QStringLiteral("/music");
    BinaryBridgeCodec::DecodedLibraryRoot share;
    share.path = QStringLiteral("/nas");
    share.name = QStringLiteral("NAS");
    share.unwatchedReason = QStringLiteral("it has more folders than the watch limit allows");
    watched.scanProblem = QStringLiteral("could not read 1 folder");
    share.trackCount = 42;
    snapshot.library.rootEntries = {watched, share};
    snapshot.library.rootPaths = {watched.path, share.path};

    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.libraryWatchEnabled(), false);
    const QVariantList entries = client.libraryRootEntries();
    QCOMPARE(entries.size(), 2);
    QVERIFY(entries[0].toMap().value(QStringLiteral("unwatchedReason")).toString().isEmpty());
    QCOMPARE(entries[1].toMap().value(QStringLiteral("unwatchedReason")).toString(),
             QStringLiteral("it has more folders than the watch limit allows"));
    QCOMPARE(entries[0].toMap().value(QStringLiteral("scanProblem")).toString(),
             QStringLiteral("could not read 1 folder"));
    QCOMPARE(entries[1].toMap().value(QStringLiteral("trackCount")).toInt(), 42);
    QCOMPARE(errors.count(), 1);
    QCOMPARE(errors[0][0].toString(),
             QStringLiteral("Not watched for changes in library folder NAS: "
                            "it has more folders than the watch limit allows"));
    QCOMPARE(errors[0][1].toInt(), int(BinaryBridgeCodec::ErrorCategoryLibrary));
    QCOMPARE(errors[0][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(errors[0][3].toString(), QStringLiteral("/nas"));

    // The same roots again: nothing changed, and they were told once.
    QVERIFY(!client.processBinarySnapshot(snapshot));
    QCOMPARE(errors.count(), 1);
    // A new reason is told.
    snapshot.library.rootEntries[1].unwatchedReason = QStringLiteral("the folder is not available");
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(errors.count(), 2);

    // A skip belongs to its folder. Refreshing the folder shows it in
    // Preferences without raising an error on every scan.
    snapshot.library.rootEntries[0].scanProblem = QStringLiteral("[unsupported-mogg]");
    QVERIFY(client.processBinarySnapshot(snapshot));
    const auto warning = client.libraryRootEntries()[0].toMap().value(QStringLiteral("scanProblem")).toString();
    QVERIFY(warning.contains(QStringLiteral("unencrypted Ogg Vorbis")));
    QCOMPARE(errors.count(), 3);
    QCOMPARE(errors.last()[0].toString(), warning);
    QCOMPARE(errors.last()[2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QCOMPARE(errors.last()[3].toString(), watched.path);
    snapshot.library.scanInProgress = true;
    client.processBinarySnapshot(snapshot);
    snapshot.library.scanInProgress = false;
    client.processBinarySnapshot(snapshot);
    QCOMPARE(errors.count(), 3);

    // The setting is sent, and shown before the backend answers.
    snapshot.settings.libraryWatchEnabled = true;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(client.libraryWatchEnabled(), true);
    client.setLibraryWatchEnabled(false);
    QCOMPARE(client.libraryWatchEnabled(), false);
}

void BridgeClientTest::expectedUnwatchedLibraryRootsAreShownButNotReported() {
    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    const QString reason = QStringLiteral("it is on a network or FUSE file system (nfs4)");
    const QString logged = QStringLiteral("[library] not watching /nas: ") + reason;
    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    BinaryBridgeCodec::DecodedLibraryRoot share;
    share.path = QStringLiteral("/nas");
    share.unwatchedReason = reason;
    share.unwatchedExpected = true;
    snapshot.library.rootEntries = {share};
    snapshot.library.rootPaths = {share.path};

    QVERIFY(client.processBinarySnapshot(snapshot));
    const QVariantList entries = client.libraryRootEntries();
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].toMap().value(QStringLiteral("unwatchedReason")).toString(), reason);
    QCOMPARE(errors.count(), 0);
    const auto loggedCount = [&client, &logged]() {
        return std::count_if(client.m_diagnosticsLines.cbegin(), client.m_diagnosticsLines.cend(),
                             [&logged](const QString &line) { return line.endsWith(logged); });
    };
    QCOMPARE(loggedCount(), 1);

    // Every later snapshot stays as quiet, in the log as well.
    QVERIFY(!client.processBinarySnapshot(snapshot));
    QCOMPARE(errors.count(), 0);
    QCOMPARE(loggedCount(), 1);

    // The share going away is a problem, and is reported, and logged as one.
    snapshot.library.rootEntries[0].unwatchedReason = QStringLiteral("the folder is not available");
    snapshot.library.rootEntries[0].unwatchedExpected = false;
    QVERIFY(client.processBinarySnapshot(snapshot));
    QCOMPARE(errors.count(), 1);
    QCOMPARE(errors[0][2].toInt(), int(BinaryBridgeCodec::ErrorSeverityWarning));
    QVERIFY2(client.m_diagnosticsLines.last().endsWith(
                 QStringLiteral("[library] warning: Not watched for changes in library folder "
                                "/nas: the folder is not available (/nas)")),
             qPrintable(client.m_diagnosticsLines.last()));
}

void BridgeClientTest::searchExtendedMatchDetailsDecodeAndHighlight() {
    QByteArray bytes;
    const auto append = [&bytes](auto value) { auto le = qToLittleEndian(value); bytes.append(reinterpret_cast<const char *>(&le), sizeof(le)); };
    const auto text = [&bytes, &append](const QString &value) { const auto utf8 = value.toUtf8(); append(quint32(utf8.size())); bytes.append(utf8); };
    append(quint8('S')); append(quint8(4)); append(quint16(1)); append(quint32(9));
    append(quint32(0)); append(quint32(0)); append(quint32(1));
    append(quint8(3)); append(quint32(0)); append(qint32(1997)); append(quint16(1)); append(quint32(0)); append(quint32(0));
    for (const auto &value : QStringList{"Song", "Artist", "Album", "", "", "", "", "", "", "track|/fixture/song", "/fixture/song", "Comment: remaster"}) text(value);
    BinaryBridgeCodec::DecodedSearchResults decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSearchResultsFrame(bytes, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.rows[0].matchDetail, QStringLiteral("Comment: remaster"));
    // A length that is not known.
    decoded.rows[0].lengthSeconds = -1.0f;
    BridgeClient client; isolateBridgeClient(client);
    client.m_latestGlobalSearchSeqSent = 9;
    QVERIFY(client.processSearchResultsFrame(decoded));
    client.applyDeferredSearchDisplayRows();
    // Row 0 is the Tracks heading.
    QCOMPARE(client.m_globalSearchModel.data(client.m_globalSearchModel.index(0), GlobalSearchResultsModel::KindRole).toString(), QStringLiteral("section"));
    // Its length as the queue and the transport write one not known: en
    // dashes, not hyphens.
    QCOMPARE(client.m_globalSearchModel.data(client.m_globalSearchModel.index(1), GlobalSearchResultsModel::LengthTextRole).toString(), QStringLiteral("\u2013:\u2013\u2013"));
    QCOMPARE(client.m_globalSearchModel.data(client.m_globalSearchModel.index(1), GlobalSearchResultsModel::MatchDetailRole).toString(), QStringLiteral("Comment: remaster"));
    QCOMPARE(client.m_globalSearchModel.highlightText("Comment: anniversary remaster", "comment:\"anniversary remaster\""), QStringLiteral("Comment: <b>anniversary remaster</b>"));
    QCOMPARE(client.m_globalSearchModel.highlightText("live:oslo", "live:oslo"), QStringLiteral("<b>live:oslo</b>"));
    bytes.chop(1);
    QVERIFY(!BinaryBridgeCodec::decodeSearchResultsFrame(bytes, &decoded, &error));
}

void BridgeClientTest::searchResultsRankFilterAndHighlight() {
    GlobalSearchResultsModel model;
    QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;
    for (const QString &type : {QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("track")}) {
        GlobalSearchResultsModel::SearchDisplayRow row;
        row.kind = "item"; row.rowType = type; row.label = "Blue"; row.score = 0;
        rows.push_back(row);
    }
    // Weak album matches must stay below every stronger track, even beyond
    // the first three positions. Matching copies expose their library roots.
    for (int i = 0; i < 5; ++i) {
        auto row = rows.last(); row.label = QStringLiteral("Track %1").arg(i); row.score = 1;
        rows.push_back(row);
    }
    auto weak = rows[1]; weak.label = "Weak album"; weak.score = 6;
    rows.push_back(weak);
    auto copy = rows[1]; copy.rootLabel = "Surround";
    rows[1].rootLabel = "Stereo";
    rows.push_back(copy);
    model.presentSearchRows(rows);
    // One section per type, in the order of their best match; on a tie,
    // albums first, then tracks, then artists. Within a section, by score.
    const auto kindAndType = [&model](int index) {
        return model.rowDataAt(index).value("kind").toString() + QLatin1Char(':') + model.rowDataAt(index).value("rowType").toString();
    };
    QCOMPARE(model.rowCount(), 13); // Three headings, no repeated results.
    QCOMPARE(kindAndType(0), QStringLiteral("section:album"));
    QCOMPARE(kindAndType(1), QStringLiteral("item:album"));
    QCOMPARE(kindAndType(2), QStringLiteral("item:album"));
    QVERIFY(model.rowDataAt(1).value("showRoot").toBool());
    QVERIFY(model.rowDataAt(2).value("showRoot").toBool());
    QCOMPARE(model.rowDataAt(3).value("label").toString(), QStringLiteral("Weak album"));
    QVERIFY(!model.rowDataAt(3).value("showRoot").toBool());
    QCOMPARE(kindAndType(4), QStringLiteral("section:track"));
    QCOMPARE(model.rowDataAt(5).value("label").toString(), QStringLiteral("Blue"));
    // A section with another after it shows its first five results, then
    // its link, which counts them all (#1041).
    QCOMPARE(model.rowDataAt(9).value("label").toString(), QStringLiteral("Track 3"));
    QCOMPARE(kindAndType(10), QStringLiteral("more:track"));
    QCOMPARE(model.rowDataAt(10).value("count").toInt(), 6);
    QCOMPARE(model.rowDataAt(10).value("shownCount").toInt(), 5);
    QCOMPARE(kindAndType(11), QStringLiteral("section:artist"));
    QCOMPARE(kindAndType(12), QStringLiteral("item:artist"));
    QVERIFY(!model.isSelectableIndex(0));
    QCOMPARE(model.nextSelectableIndex(-1, 1, false), 1);
    QCOMPARE(model.nextSelectableIndex(9, 1, false), 10);
    QCOMPARE(model.nextSelectableIndex(10, 1, false), 12);
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 2), 7);
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 5), -1);
    QCOMPARE(model.indexOfResult(QStringLiteral("artist"), 0), 12);
    // The search has them all: its "Show all" shows them at once, with
    // nothing to fetch.
    QVERIFY(!model.hasMoreToFetch(QStringLiteral("track")));
    QSignalSpy shown(&model, &GlobalSearchResultsModel::searchRowsChanged);
    model.showAllOf(QStringLiteral("track"));
    QCOMPARE(shown.count(), 1);
    QCOMPARE(model.rowCount(), 13);
    QCOMPARE(model.rowDataAt(10).value("label").toString(), QStringLiteral("Track 4"));
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 5), 10);
    QCOMPARE(kindAndType(11), QStringLiteral("section:artist"));
    model.resetShownSections();
    model.presentSearchRows(rows);
    QCOMPARE(kindAndType(10), QStringLiteral("more:track"));

    // 20 tracks lead, with an album after them: five show, then the album
    // section, which keeps its own budget of ten as the last.
    QVector<GlobalSearchResultsModel::SearchDisplayRow> leading;
    for (int i = 0; i < 20; ++i) {
        GlobalSearchResultsModel::SearchDisplayRow row;
        row.kind = "item"; row.rowType = "track"; row.label = QStringLiteral("Harbor Song %1").arg(i, 2, 10, QLatin1Char('0'));
        row.score = 0;
        leading.push_back(row);
    }
    for (int i = 0; i < 10; ++i) {
        GlobalSearchResultsModel::SearchDisplayRow row;
        row.kind = "item"; row.rowType = "album"; row.label = QStringLiteral("Harbor Album %1").arg(i); row.score = 1;
        leading.push_back(row);
    }
    model.presentSearchRows(leading, {0, 14, 26}, true);
    QCOMPARE(kindAndType(0), QStringLiteral("section:track"));
    QCOMPARE(kindAndType(6), QStringLiteral("more:track"));
    QCOMPARE(model.rowDataAt(6).value("count").toInt(), 26);
    QCOMPARE(kindAndType(7), QStringLiteral("section:album"));
    QCOMPARE(model.indexOfResult(QStringLiteral("album"), 9), 17);
    QCOMPARE(kindAndType(18), QStringLiteral("more:album"));
    QCOMPARE(model.rowDataAt(18).value("shownCount").toInt(), 10);
    QCOMPARE(model.rowCount(), 19);
    // Six tracks more to fetch: "Show all" waits for them, rather than show
    // the 20 the search has and then move the rows again.
    QVERIFY(model.hasMoreToFetch(QStringLiteral("track")));
    model.showAllOf(QStringLiteral("track"));
    QCOMPARE(shown.count(), 3);
    QCOMPARE(kindAndType(6), QStringLiteral("more:track"));
    for (int i = 20; i < 26; ++i) {
        auto row = leading.first(); row.label = QStringLiteral("Harbor Song %1").arg(i); row.score = 0.5f;
        leading.insert(i, row);
    }
    model.presentSearchRows(leading, {0, 14, 26}, true);
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 25), 26);
    QCOMPARE(kindAndType(27), QStringLiteral("section:album"));
    QVERIFY(!model.hasMoreToFetch(QStringLiteral("track")));
    // A single section keeps its budget.
    model.resetShownSections();
    leading.resize(20);
    model.presentSearchRows(leading, {0, 0, 26}, true);
    QCOMPARE(model.rowCount(), 22);
    QCOMPARE(kindAndType(21), QStringLiteral("more:track"));
    QCOMPARE(model.rowDataAt(21).value("shownCount").toInt(), 20);
    // A weak album section goes after stronger tracks.
    auto weakOnly = rows;
    weakOnly.removeIf([](const auto &row) { return row.rowType == QStringLiteral("album") && row.label != QStringLiteral("Weak album"); });
    model.presentSearchRows(weakOnly);
    QTRY_COMPARE(model.rowCount(), 11);
    QCOMPARE(kindAndType(0), QStringLiteral("section:track"));
    QCOMPARE(kindAndType(model.rowCount() - 2), QStringLiteral("section:album"));
    // Equal matches keep the bridge's order: an album's tracks in its
    // order, not A–Z (#1044).
    QVector<GlobalSearchResultsModel::SearchDisplayRow> albumOrder;
    for (const QString &label : {QStringLiteral("Zephyr Lane"), QStringLiteral("Marble Steps"), QStringLiteral("Amber Road")}) {
        GlobalSearchResultsModel::SearchDisplayRow row;
        row.kind = "item"; row.rowType = "track"; row.label = label; row.score = 5.5f;
        albumOrder.push_back(row);
    }
    model.presentSearchRows(albumOrder);
    QCOMPARE(model.rowDataAt(1).value("label").toString(), QStringLiteral("Zephyr Lane"));
    QCOMPARE(model.rowDataAt(2).value("label").toString(), QStringLiteral("Marble Steps"));
    QCOMPARE(model.rowDataAt(3).value("label").toString(), QStringLiteral("Amber Road"));
    // The match's runs, for the title's emphasis.
    const auto segments = [&model](const QString &text, const QString &query) {
        QStringList out;
        for (const QVariant &segment : model.highlightSegments(text, query)) {
            const auto map = segment.toMap();
            out << (map.value("match").toBool() ? QStringLiteral("[%1]") : QStringLiteral("%1")).arg(map.value("text").toString());
        }
        return out;
    };
    QCOMPARE(segments(QStringLiteral("Meridian Line"), QStringLiteral("meridian")),
             (QStringList{QStringLiteral("[Meridian]"), QStringLiteral(" Line")}));
    QCOMPARE(segments(QStringLiteral("The Quiet Meridian"), QStringLiteral("quiet merid")),
             (QStringList{QStringLiteral("The "), QStringLiteral("[Quiet]"), QStringLiteral(" "), QStringLiteral("[Merid]"), QStringLiteral("ian")}));
    QCOMPARE(segments(QString::fromUtf8("Björk"), QStringLiteral("bjork")), QStringList{QString::fromUtf8("[Björk]")});
    QCOMPARE(segments(QStringLiteral("Grey Lines"), QStringLiteral("blue")), QStringList{QStringLiteral("Grey Lines")});
    QVERIFY(model.highlightSegments(QString(), QStringLiteral("blue")).isEmpty());
    QCOMPARE(model.highlightText("Album: Signify", "type:album signify"), QStringLiteral("Album: <b>Signify</b>"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Björk & <Blue>"), "bjork blue"), QString::fromUtf8("<b>Björk</b> &amp; &lt;<b>Blue</b>&gt;"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Cafe\xcc\x81"), "cafe"), QString::fromUtf8("<b>Cafe\xcc\x81</b>"));
    // Letters without a decomposition match their base letters, as the
    // Rust search folds them.
    QCOMPARE(model.highlightText(QString::fromUtf8("Øystein Sørensen"), "oystein sorensen"),
             QString::fromUtf8("<b>Øystein</b> <b>Sørensen</b>"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Straße"), "strasse"), QString::fromUtf8("<b>Straße</b>"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Ægir Łódź"), "aegir lodz"),
             QString::fromUtf8("<b>Ægir</b> <b>Łódź</b>"));
    // A match of part of a letter's spelling highlights the whole letter.
    QCOMPARE(model.highlightText(QString::fromUtf8("Ægir"), "a"), QString::fromUtf8("<b>Æ</b>gir"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Ægir"), "eg"), QString::fromUtf8("<b>Æg</b>ir"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Œuvre"), "o"), QString::fromUtf8("<b>Œ</b>uvre"));
    QCOMPARE(model.highlightText(QString::fromUtf8("Þór"), "t"), QString::fromUtf8("<b>Þ</b>ór"));
    QCOMPARE(model.highlightText(QString::fromUtf8("\xc3\x86\xcc\x81x"), "a"),
             QString::fromUtf8("<b>\xc3\x86\xcc\x81</b>x")); // Ǽ decomposed
}

void BridgeClientTest::searchProtocolTotalsAndExpansion() {
    QByteArray bytes;
    const auto append = [&bytes](auto value) { auto le = qToLittleEndian(value); bytes.append(reinterpret_cast<const char *>(&le), sizeof(le)); };
    append(quint8('S')); append(quint8(3)); append(quint16(0)); append(quint32(9));
    append(quint32(7)); append(quint32(12)); append(quint32(500));
    BinaryBridgeCodec::DecodedSearchResults decoded;
    QString error;
    QVERIFY2(BinaryBridgeCodec::decodeSearchResultsFrame(bytes, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.seq, 9u); QCOMPARE(decoded.totals[2], 500u);
    bytes.chop(1);
    QVERIFY(!BinaryBridgeCodec::decodeSearchResultsFrame(bytes, &decoded, &error));
    // The limits of the artists, albums and tracks follow the query.
    const auto command = BinaryBridgeCodec::encodeCommandSearchQuery(BinaryBridgeCodec::CmdSetSearchQuery, 9, "blue",
                                                                     {0, 12, 500});
    QCOMPARE(qFromLittleEndian<quint32>(command.constData() + command.size() - 12), 0u);
    QCOMPARE(qFromLittleEndian<quint32>(command.constData() + command.size() - 8), 12u);
    QCOMPARE(qFromLittleEndian<quint32>(command.constData() + command.size() - 4), 500u);
    BridgeClient client; isolateBridgeClient(client);
    client.m_globalSearchTotals = {7, 12, 500};
    client.m_globalSearchArtistCount = 5;
    client.m_globalSearchAlbumCount = 10;
    client.m_globalSearchTrackCount = 20;
    client.m_pendingGlobalSearchQuery = "blue";
    QVERIFY(client.globalSearchCanExpand());
    // A section's "Show all": every result of its type; the others keep
    // their limits, and with them their own "Show all" (#1043).
    using Limits = std::array<quint32, 3>;
    client.expandGlobalSearch(QStringLiteral("track"));
    QCOMPARE(client.m_globalSearchLimits, (Limits{0, 0, 500}));
    QVERIFY(client.m_globalSearchBusy);
    QVERIFY(!client.globalSearchCanExpand());
    // A section expanded before stays so.
    client.m_globalSearchBusy = false;
    client.m_globalSearchTrackCount = 500;
    client.expandGlobalSearch(QStringLiteral("album"));
    QCOMPARE(client.m_globalSearchLimits, (Limits{0, 12, 500}));
    // A section that shows every result fetches nothing.
    client.m_globalSearchBusy = false;
    client.m_globalSearchArtistCount = 7;
    client.expandGlobalSearch(QStringLiteral("artist"));
    QCOMPARE(client.m_globalSearchLimits, (Limits{0, 12, 500}));
    QVERIFY(!client.m_globalSearchBusy);
    // Without a type, every type; at most 2,000.
    client.m_globalSearchLimits = {};
    client.m_globalSearchArtistCount = 5;
    client.m_globalSearchTotals = {7, 12, 5000};
    client.expandGlobalSearch();
    QCOMPARE(client.m_globalSearchLimits, (Limits{7, 12, 2000}));
    // A section expanded for one query shows its first results again for
    // the next, once they arrive; until then the rows shown stay.
    QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;
    for (const QString &type : {QStringLiteral("album"), QStringLiteral("track")}) {
        for (int i = 0; i < 8; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = "item"; row.rowType = type; row.label = QStringLiteral("Blue %1").arg(i);
            row.score = type == QStringLiteral("track") ? 0 : 1;
            rows.push_back(row);
        }
    }
    GlobalSearchResultsModel &model = client.m_globalSearchModel;
    model.presentSearchRows(rows, {0, 8, 8}, false);
    model.showAllOf(QStringLiteral("track"));
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 7), 8);
    client.setGlobalSearchQuery("new query");
    QCOMPARE(client.m_globalSearchLimits, Limits{});
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 7), 8);
    model.presentSearchRows(rows, {0, 8, 8}, false);
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 5), -1);

    // Version 6 carries the suggestion after the totals.
    QByteArray suggested;
    const auto appendTo = [&suggested](auto value) { auto le = qToLittleEndian(value); suggested.append(reinterpret_cast<const char *>(&le), sizeof(le)); };
    appendTo(quint8('S')); appendTo(quint8(6)); appendTo(quint16(0)); appendTo(quint32(10));
    appendTo(quint32(0)); appendTo(quint32(0)); appendTo(quint32(0));
    appendTo(quint32(8)); suggested.append("meridian");
    QVERIFY2(BinaryBridgeCodec::decodeSearchResultsFrame(suggested, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.suggestion, QStringLiteral("meridian"));
    QVERIFY(!decoded.refresh);
    suggested.chop(1);
    QVERIFY(!BinaryBridgeCodec::decodeSearchResultsFrame(suggested, &decoded, &error));
    // Version 7 carries after it whether the rows refresh the query's
    // after a library change (#1045).
    suggested.append('n');
    suggested[1] = char(7);
    QVERIFY(!BinaryBridgeCodec::decodeSearchResultsFrame(suggested, &decoded, &error));
    appendTo(quint8(1));
    QVERIFY2(BinaryBridgeCodec::decodeSearchResultsFrame(suggested, &decoded, &error), qPrintable(error));
    QVERIFY(decoded.refresh);
}

// Rows of the query shown, searched again after a library change, replace
// its rows as a refresh: with its limits, its sections as expanded, and
// only for the query shown (#1045).
void BridgeClientTest::searchRefreshAfterALibraryChangeKeepsTheQuerysState() {
    BridgeClient client; isolateBridgeClient(client);
    using Limits = std::array<quint32, 3>;
    client.m_pendingGlobalSearchQuery = client.m_lastGlobalSearchQuerySent = QStringLiteral("signal");
    client.m_globalSearchLimits = client.m_lastGlobalSearchLimitsSent = {0, 0, 40};
    client.m_latestGlobalSearchSeqSent = 5;
    const auto frameOf = [](quint32 seq, bool refresh, const QString &retitled) {
        BridgeClient::SearchWorkerOutputFrame frame;
        frame.seq = seq;
        frame.refresh = refresh;
        frame.totals = {0, 2, 8};
        frame.albumCount = 2;
        frame.trackCount = 8;
        for (int i = 0; i < 8; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = "item"; row.rowType = "track"; row.score = 0;
            row.label = i == 2 && !retitled.isEmpty() ? retitled : QStringLiteral("Signal %1").arg(i);
            row.trackPath = QStringLiteral("/fixture/signal%1.flac").arg(i);
            frame.displayRows.push_back(row);
        }
        for (int i = 0; i < 2; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = "item"; row.rowType = "album"; row.score = 1;
            row.label = QStringLiteral("Signal Album %1").arg(i);
            row.albumKey = QStringLiteral("album|/fixture|Artist|Signal Album %1").arg(i);
            frame.displayRows.push_back(row);
        }
        return frame;
    };
    GlobalSearchResultsModel &model = client.m_globalSearchModel;
    QSignalSpy shown(&model, &GlobalSearchResultsModel::searchRowsChanged);
    QVERIFY(client.applyPreparedSearchResultsFrame(frameOf(5, false, {})));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(shown.count(), 1);
    QVERIFY(!shown.last().at(0).toBool());
    // The tracks lead and show five, until the user shows them all.
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 7), -1);
    model.showAllOf(QStringLiteral("track"));
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 7), 8);

    // A tag edit retitled a track: the refresh shows it, and keeps the
    // section expanded and the query's limits.
    QVERIFY(client.applyPreparedSearchResultsFrame(frameOf(5, true, QStringLiteral("Signal Flare"))));
    client.applyDeferredSearchDisplayRows();
    QVERIFY(shown.last().at(0).toBool());
    QCOMPARE(model.rowDataAt(3).value("label").toString(), QStringLiteral("Signal Flare"));
    QCOMPARE(model.indexOfResult(QStringLiteral("track"), 7), 8);
    QCOMPARE(client.m_globalSearchLimits, (Limits{0, 0, 40}));
    QVERIFY(!client.m_globalSearchBusy);
    QCOMPARE(client.m_globalSearchResultsQuery, QStringLiteral("signal"));
    // The same answer again is no refresh.
    QVERIFY(!client.applyPreparedSearchResultsFrame(frameOf(5, false, {})));

    // A newer query was sent: the shown query's refresh is stale, and the
    // newer one's first rows are new rows, whatever they say.
    client.m_latestGlobalSearchSeqSent = 6;
    QVERIFY(!client.applyPreparedSearchResultsFrame(frameOf(5, true, {})));
    QVERIFY(client.applyPreparedSearchResultsFrame(frameOf(6, true, {})));
    client.applyDeferredSearchDisplayRows();
    QVERIFY(!shown.last().at(0).toBool());

    // A section shown whole stays so when a refresh puts another before
    // it, so the result selected in it stays shown and selected.
    GlobalSearchResultsModel reordered;
    const auto rows = [](float trackScore) {
        QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;
        for (int i = 0; i < 8; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = "item"; row.rowType = "album"; row.score = 1;
            row.label = QStringLiteral("Signal Album %1").arg(i);
            row.albumKey = QStringLiteral("album|/fixture|Artist|Signal Album %1").arg(i);
            rows.push_back(row);
        }
        for (int i = 0; i < 2; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = "item"; row.rowType = "track"; row.score = trackScore;
            row.label = QStringLiteral("Signal %1").arg(i);
            row.trackPath = QStringLiteral("/fixture/signal%1.flac").arg(i);
            rows.push_back(row);
        }
        return rows;
    };
    reordered.presentSearchRows(rows(0), {0, 8, 2});
    const int lastAlbum = reordered.indexOfResult(QStringLiteral("album"), 7);
    QVERIFY(lastAlbum > 0);
    reordered.presentSearchRows(rows(2), {0, 8, 2}, false, true);
    QCOMPARE(reordered.indexOfResult(QStringLiteral("album"), 7), 8);
    QCOMPARE(reordered.indexAfterRefresh(lastAlbum), 8);
    // In a section that shows its first five, a shown result a refresh
    // moves past them stays shown.
    GlobalSearchResultsModel cutoff;
    cutoff.presentSearchRows(rows(2), {0, 8, 2});
    const int fifth = cutoff.indexOfResult(QStringLiteral("album"), 4);
    QCOMPARE(cutoff.indexOfResult(QStringLiteral("album"), 5), -1);
    auto better = rows(2);
    better.front().score = 0.5f;
    better.front().label = QStringLiteral("Signal Album New");
    better.front().albumKey = QStringLiteral("album|/fixture|Artist|Signal Album New");
    better.push_back(rows(2).front());
    cutoff.presentSearchRows(better, {0, 9, 2}, false, true);
    const int moved = cutoff.indexAfterRefresh(fifth);
    QCOMPARE(cutoff.rowDataAt(moved).value("label").toString(), QStringLiteral("Signal Album 4"));
}

void BridgeClientTest::searchDeferredResultsRejectSupersededQuery() {
    BridgeClient client; isolateBridgeClient(client);
    client.m_latestGlobalSearchSeqSent = 2;
    BridgeClient::SearchWorkerOutputFrame oldFrame; oldFrame.seq = 1;
    QVERIFY(!client.applyPreparedSearchResultsFrame(std::move(oldFrame)));
    BridgeClient::SearchWorkerOutputFrame frame; frame.seq = 2;
    frame.trackCount = 1; frame.totals = {0, 0, 30};
    GlobalSearchResultsModel::SearchDisplayRow row; row.kind = "item"; row.rowType = "track"; row.label = "Old";
    frame.displayRows.push_back(row);
    QVERIFY(client.applyPreparedSearchResultsFrame(std::move(frame)));
    client.setGlobalSearchQuery("new");
    QVERIFY(client.m_deferredSearchDisplayRows.isEmpty());
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.m_globalSearchModel.rowCount(), 0);
    QVERIFY(client.m_globalSearchBusy);
}

// A query edited and typed back to the one sent last before the debounce
// ends is sent again, and its answer ends the search the edits started:
// it stayed busy, so the palette held an Enter pressed then for good (#723).
void BridgeClientTest::searchTypedBackToTheQuerySentEndsItsSearch() {
    BridgeClient client;
    QVERIFY(client.m_ffiBridge != nullptr);
    // "mer" was sent and its results shown.
    client.setGlobalSearchQuery(QStringLiteral("mer"));
    client.m_globalSearchDebounceTimer.stop();
    client.flushGlobalSearchQuery();
    const quint32 merSeq = client.m_latestGlobalSearchSeqSent;
    QCOMPARE(client.m_lastGlobalSearchQuerySent, QStringLiteral("mer"));
    client.m_globalSearchBusy = false;

    client.setGlobalSearchQuery(QStringLiteral("merx"));
    client.setGlobalSearchQuery(QStringLiteral("mer"));
    QVERIFY(client.m_globalSearchBusy);
    QVERIFY(client.m_globalSearchDebounceTimer.isActive());
    client.m_globalSearchDebounceTimer.stop();
    client.flushGlobalSearchQuery();
    QVERIFY(client.m_latestGlobalSearchSeqSent != merSeq);

    BridgeClient::SearchWorkerOutputFrame frame;
    frame.seq = client.m_latestGlobalSearchSeqSent;
    frame.trackCount = 1;
    frame.totals = {0, 0, 1};
    GlobalSearchResultsModel::SearchDisplayRow row;
    row.kind = "item";
    row.rowType = "track";
    row.label = "Meridian Line";
    frame.displayRows.push_back(row);
    QVERIFY(client.applyPreparedSearchResultsFrame(std::move(frame)));
    client.applyDeferredSearchDisplayRows();
    QVERIFY(!client.m_globalSearchBusy);
    QCOMPARE(client.m_globalSearchModel.rowCount(), 2);
    isolateBridgeClient(client);
}

void BridgeClientTest::searchSuggestionAndMoreRowsArriveWithTheirResults() {
    BridgeClient client; isolateBridgeClient(client);
    const auto present = [&client](quint32 seq, const QVariantList &totals, const QString &suggestion, bool withRow) {
        client.m_latestGlobalSearchSeqSent = seq;
        BridgeClient::SearchWorkerOutputFrame frame; frame.seq = seq;
        frame.totals = totals;
        frame.suggestion = suggestion;
        if (withRow) {
            GlobalSearchResultsModel::SearchDisplayRow row; row.kind = "item"; row.rowType = "track"; row.label = "Blue";
            frame.trackCount = 1;
            frame.displayRows.push_back(row);
        }
        return client.applyPreparedSearchResultsFrame(std::move(frame));
    };
    QVERIFY(present(3, {0, 0, 0}, QStringLiteral("meridian"), false));
    // It shows with its rows, not before them.
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QString());
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QStringLiteral("meridian"));
    QCOMPARE(client.m_globalSearchModel.rowCount(), 0);

    // Results replace it; a section that shows fewer than were found ends
    // in a selectable "more" row.
    QVERIFY(present(4, {0, 0, 30}, QString(), true));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QString());
    QCOMPARE(client.m_globalSearchModel.rowCount(), 3);
    QVariantMap more = client.m_globalSearchModel.rowDataAt(2);
    QCOMPARE(more.value("kind").toString(), QStringLiteral("more"));
    QCOMPARE(more.value("rowType").toString(), QStringLiteral("track"));
    QCOMPARE(more.value("count").toInt(), 30);
    QCOMPARE(more.value("shownCount").toInt(), 1);
    QVERIFY(client.m_globalSearchModel.isSelectableIndex(2));
    QCOMPARE(client.m_globalSearchModel.nextSelectableIndex(1, 1, false), 2);

    // At the most a search shows, a note that cannot be selected.
    client.m_globalSearchLimits.fill(GlobalSearchResultsModel::kMaxShownPerType);
    QVERIFY(present(5, {0, 0, 5000}, QString(), true));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.m_globalSearchModel.rowDataAt(2).value("kind").toString(), QStringLiteral("truncated"));
    QVERIFY(!client.m_globalSearchModel.isSelectableIndex(2));

    // The query the results answer, which the palette's message names:
    // kept, with the suggestion, while a newer query's search runs, that
    // query once its results arrive (#1039). Clearing the query drops
    // both. (No backend here sends the queries; the test does.)
    client.setGlobalSearchQuery(QStringLiteral("merdian"));
    client.m_globalSearchDebounceTimer.stop();
    client.m_lastGlobalSearchQuerySent = QStringLiteral("merdian");
    QVERIFY(present(6, {0, 0, 0}, QStringLiteral("meridian"), false));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QStringLiteral("meridian"));
    QCOMPARE(client.property("globalSearchResultsQuery").toString(), QStringLiteral("merdian"));
    client.setGlobalSearchQuery(QStringLiteral("merdiann"));
    QVERIFY(client.m_globalSearchBusy);
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QStringLiteral("meridian"));
    QCOMPARE(client.property("globalSearchResultsQuery").toString(), QStringLiteral("merdian"));
    client.m_globalSearchDebounceTimer.stop();
    client.m_lastGlobalSearchQuerySent = QStringLiteral("merdiann");
    QVERIFY(present(7, {0, 0, 0}, QStringLiteral("meridian"), false));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(client.property("globalSearchResultsQuery").toString(), QStringLiteral("merdiann"));
    client.setGlobalSearchQuery(QString());
    QCOMPARE(client.property("globalSearchSuggestion").toString(), QString());
    QCOMPARE(client.property("globalSearchResultsQuery").toString(), QString());
}

void BridgeClientTest::searchModelDelegateTypeValuesCorrect() {
    GlobalSearchResultsModel model;
    QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;

    GlobalSearchResultsModel::SearchDisplayRow section;
    section.kind = QStringLiteral("section");
    section.rowType = QStringLiteral("artist");
    rows.push_back(section);

    GlobalSearchResultsModel::SearchDisplayRow columns;
    columns.kind = QStringLiteral("columns");
    columns.rowType = QStringLiteral("album");
    rows.push_back(columns);

    GlobalSearchResultsModel::SearchDisplayRow item;
    item.kind = QStringLiteral("item");
    item.rowType = QStringLiteral("track");
    rows.push_back(item);

    model.replaceRows(rows);

    const int dtRole = GlobalSearchResultsModel::DelegateTypeRole;
    QCOMPARE(model.data(model.index(0), dtRole).toString(), QStringLiteral("section"));
    QCOMPARE(model.data(model.index(1), dtRole).toString(), QStringLiteral("columns-album"));
    QCOMPARE(model.data(model.index(2), dtRole).toString(), QStringLiteral("track"));
}

// Clearing the query keeps the model's rows, marked retained, and zeroes the
// counts; the next results clear the mark.
void BridgeClientTest::clearSearchQueryRetainsModelRows() {
    BridgeClient client;
    isolateBridgeClient(client);

    // Simulate having an active search with results.
    QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;
    GlobalSearchResultsModel::SearchDisplayRow row;
    row.kind = QStringLiteral("item");
    row.rowType = QStringLiteral("track");
    row.label = QStringLiteral("Test Track");
    rows.push_back(row);
    client.m_globalSearchModel.replaceRows(rows);
    client.m_globalSearchArtistCount = 0;
    client.m_globalSearchAlbumCount = 0;
    client.m_globalSearchTrackCount = 1;
    // Set non-empty pending query so the empty→clear transition path runs.
    client.m_pendingGlobalSearchQuery = QStringLiteral("test");
    client.m_lastGlobalSearchQuerySent = QStringLiteral("test");

    client.setGlobalSearchQuery(QStringLiteral(""));

    QCOMPARE(client.m_globalSearchModel.rowCount(), 1); // Rows preserved
    QVERIFY(client.m_globalSearchModelRetained);         // Flag set
    QCOMPARE(client.m_globalSearchTrackCount, 0);        // Counts zeroed

    // New results arrive via applyPreparedSearchResultsFrame.
    BridgeClient::SearchWorkerOutputFrame frame;
    frame.seq = client.m_latestGlobalSearchSeqSent + 1;
    frame.artistCount = 0;
    frame.albumCount = 0;
    frame.trackCount = 1;
    GlobalSearchResultsModel::SearchDisplayRow newRow;
    newRow.kind = QStringLiteral("item");
    newRow.rowType = QStringLiteral("track");
    newRow.label = QStringLiteral("New Track");
    frame.displayRows.push_back(newRow);
    client.m_latestGlobalSearchSeqSent = frame.seq;
    client.applyPreparedSearchResultsFrame(std::move(frame));

    QVERIFY(!client.m_globalSearchModelRetained); // Flag cleared
}

// A first result list arrives in one insertion, so the search palette,
// whose height follows the count, reaches its height in one frame: in
// batches of 10 rows, one per event loop turn, it grew in steps.
void BridgeClientTest::searchModelInsertsAFirstResultListAtOnce() {
    GlobalSearchResultsModel model;
    QVector<GlobalSearchResultsModel::SearchDisplayRow> rows;
    for (int i = 0; i < 30; ++i) {
        GlobalSearchResultsModel::SearchDisplayRow row;
        row.kind = QStringLiteral("item");
        row.rowType = QStringLiteral("track");
        row.label = QStringLiteral("Track %1").arg(i);
        rows.push_back(row);
    }

    QSignalSpy insertSpy(&model, SIGNAL(rowsInserted(QModelIndex,int,int)));
    QSignalSpy countSpy(&model, SIGNAL(countChanged()));
    QSignalSpy shownSpy(&model, SIGNAL(searchRowsChanged(bool)));
    model.presentSearchRows(rows, {0, 0, 30});

    // The heading and the 30 tracks.
    QCOMPARE(model.rowCount(), 31);
    QCOMPARE(insertSpy.count(), 1);
    QCOMPARE(countSpy.count(), 1);
    QCOMPARE(shownSpy.count(), 1);
    QCoreApplication::processEvents();
    QCOMPARE(model.rowCount(), 31);
    QCOMPARE(insertSpy.count(), 1);
    QCOMPARE(countSpy.count(), 1);
}

// A cleared query keeps the results in the model, marked retained so the
// palette shows them as not matching, through the next query's debounce;
// that query's results take the same model's rows in place, without a
// reset, and drop the mark as they arrive.
void BridgeClientTest::searchRetainAndReuseIntegration() {
    BridgeClient client;
    isolateBridgeClient(client);
    GlobalSearchResultsModel &model = client.m_globalSearchModel;
    // The answer to the query sent last, `seq`, applied as the event loop
    // would apply it.
    const auto answer = [&client](quint32 seq, const QString &rowType, const QString &label, int count,
                                  const QVariantList &totals) {
        BridgeClient::SearchWorkerOutputFrame frame;
        frame.seq = seq;
        frame.artistCount = totals.at(0).toInt();
        frame.albumCount = totals.at(1).toInt();
        frame.trackCount = totals.at(2).toInt();
        frame.totals = totals;
        for (int i = 0; i < count; ++i) {
            GlobalSearchResultsModel::SearchDisplayRow row;
            row.kind = QStringLiteral("item");
            row.rowType = rowType;
            row.label = QStringLiteral("%1 %2").arg(label).arg(i, 2, 10, QLatin1Char('0'));
            frame.displayRows.push_back(row);
        }
        client.m_latestGlobalSearchSeqSent = seq;
        return client.applyPreparedSearchResultsFrame(std::move(frame));
    };

    // "track" was sent, and its 30 results show under their heading.
    client.m_pendingGlobalSearchQuery = QStringLiteral("track");
    client.m_lastGlobalSearchQuerySent = QStringLiteral("track");
    QVERIFY(answer(1, QStringLiteral("track"), QStringLiteral("Track"), 30, {0, 0, 30}));
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(model.rowCount(), 31);
    QVERIFY(!client.globalSearchModelRetained());

    // The query cleared: the rows stay, retained, and the counts are zero.
    QSignalSpy resultsChanged(&client, &BridgeClient::globalSearchResultsChanged);
    QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
    QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
    client.setGlobalSearchQuery(QString());
    QVERIFY(client.globalSearchModelRetained());
    QVERIFY(resultsChanged.count() > 0);
    QCOMPARE(model.rowCount(), 31);
    QCOMPARE(removed.count(), 0);
    QCOMPARE(client.m_globalSearchTrackCount, 0);

    // A new query: through its debounce, the retained rows stay.
    client.setGlobalSearchQuery(QStringLiteral("artist"));
    QVERIFY(client.m_globalSearchDebounceTimer.isActive());
    client.m_globalSearchDebounceTimer.stop();
    client.m_lastGlobalSearchQuerySent = QStringLiteral("artist");
    QVERIFY(client.globalSearchModelRetained());
    QCOMPARE(model.rowCount(), 31);

    // Its results clear the mark at once and take the model's rows in place:
    // a row kept by a view stays, and reads the new result.
    const QPersistentModelIndex kept(model.index(1));
    QVERIFY(answer(2, QStringLiteral("artist"), QStringLiteral("Artist"), 20, {20, 0, 0}));
    QVERIFY(!client.globalSearchModelRetained());
    client.applyDeferredSearchDisplayRows();
    QCOMPARE(model.rowCount(), 21);
    QCOMPARE(model.data(model.index(1), GlobalSearchResultsModel::LabelRole).toString(),
             QStringLiteral("Artist 00"));
    QCOMPARE(model.data(model.index(20), GlobalSearchResultsModel::LabelRole).toString(),
             QStringLiteral("Artist 19"));
    QCOMPARE(reset.count(), 0);
    QVERIFY(kept.isValid());
    QCOMPARE(kept.row(), 1);
    QCOMPARE(kept.data(GlobalSearchResultsModel::LabelRole).toString(), QStringLiteral("Artist 00"));
}

void BridgeClientTest::coverImageProviderLoadsValidImage() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString imagePath = tempDir.filePath(QStringLiteral("cover.png"));
    QImage source(200, 150, QImage::Format_ARGB32);
    source.fill(Qt::blue);
    QVERIFY(source.save(imagePath, "PNG"));

    CoverImageProvider provider;
    QQuickImageResponse *response = provider.requestImageResponse(imagePath, QSize());
    QVERIFY(response != nullptr);

    provider.waitForDone();
    QVERIFY(static_cast<CoverImageResponse *>(response)->isFinished());

    QQuickTextureFactory *factory = response->textureFactory();
    QVERIFY(factory != nullptr);
    QImage result = factory->image();
    QCOMPARE(result.width(), 200);
    QCOMPARE(result.height(), 150);

    delete factory;
    delete response;
}

void BridgeClientTest::coverImageProviderRespectsRequestedSize() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString imagePath = tempDir.filePath(QStringLiteral("large.png"));
    QImage source(800, 600, QImage::Format_ARGB32);
    source.fill(Qt::red);
    QVERIFY(source.save(imagePath, "PNG"));

    CoverImageProvider provider;
    QQuickImageResponse *response = provider.requestImageResponse(imagePath, QSize(100, 100));
    QVERIFY(response != nullptr);

    provider.waitForDone();
    QVERIFY(static_cast<CoverImageResponse *>(response)->isFinished());

    QQuickTextureFactory *factory = response->textureFactory();
    QVERIFY(factory != nullptr);
    QImage result = factory->image();
    // Scaled to fit within 100x100 preserving aspect ratio (800x600 → 100x75)
    QVERIFY(result.width() <= 100);
    QVERIFY(result.height() <= 100);
    QVERIFY(!result.isNull());

    delete factory;
    delete response;
}

void BridgeClientTest::coverImageProviderNeverEnlargesACover() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // The size the provider decodes `file` at for `requested`, or an
    // invalid size if it gives no image.
    const auto decodedSize = [](const QString &file, const QSize &requested) {
        CoverImageProvider provider;
        std::unique_ptr<QQuickImageResponse> response(
            provider.requestImageResponse(file, requested));
        provider.waitForDone();
        std::unique_ptr<QQuickTextureFactory> factory(response->textureFactory());
        if (factory == nullptr) {
            return QSize();
        }
        return factory->image().size();
    };

    // JPEG decodes at the scaled size itself; PNG is scaled after decoding.
    for (const char *format : {"JPG", "PNG"}) {
        const QString suffix = QString::fromLatin1(format).toLower();
        const QString square = tempDir.filePath(QStringLiteral("square.") + suffix);
        const QString wide = tempDir.filePath(QStringLiteral("wide.") + suffix);
        QImage squareImage(1000, 1000, QImage::Format_RGB32);
        squareImage.fill(Qt::darkCyan);
        QVERIFY(squareImage.save(square, format));
        QImage wideImage(1000, 500, QImage::Format_RGB32);
        wideImage.fill(Qt::darkMagenta);
        QVERIFY(wideImage.save(wide, format));

        // The album art viewer asks for the size of a large window: the
        // cover is decoded at its own size, not enlarged to 1412x1412, so it
        // takes 1000 * 1000 * 4 bytes instead of 1412 * 1412 * 4.
        QCOMPARE(decodedSize(square, QSize(3440, 1412)), QSize(1000, 1000));
        QCOMPARE(decodedSize(wide, QSize(3440, 1412)), QSize(1000, 500));
        QCOMPARE(decodedSize(wide, QSize(3440, 400)), QSize(800, 400));
        // A request no larger than either side still scales the cover down.
        QCOMPARE(decodedSize(square, QSize(500, 500)), QSize(500, 500));
        QCOMPARE(decodedSize(wide, QSize(500, 500)), QSize(500, 250));
        QCOMPARE(decodedSize(square, QSize(1000, 1000)), QSize(1000, 1000));
        // An invalid size asks for the cover as it is.
        QCOMPARE(decodedSize(square, QSize()), QSize(1000, 1000));
        QCOMPARE(decodedSize(wide, QSize()), QSize(1000, 500));
        // An empty size gives no image, as it did before.
        QCOMPARE(decodedSize(square, QSize(0, 0)), QSize());
        QCOMPARE(decodedSize(square, QSize(500, 0)), QSize());
    }

    // A source of unknown size keeps the size fitted to the request.
    QCOMPARE(CoverImageResponse::decodeSize(QSize(), QSize(300, 200)),
             QSize().scaled(QSize(300, 200), Qt::KeepAspectRatio));
    QCOMPARE(CoverImageResponse::decodeSize(QSize(600, 600), QSize(3440, 1412)),
             QSize(600, 600));
    QCOMPARE(CoverImageResponse::decodeSize(QSize(2000, 3000), QSize(3440, 1412)),
             QSize(941, 1412));
}

void BridgeClientTest::coverImageProviderHandlesMissingFile() {
    CoverImageProvider provider;
    QQuickImageResponse *response = provider.requestImageResponse(
        QStringLiteral("/nonexistent/path/cover.jpg"), QSize());
    QVERIFY(response != nullptr);

    provider.waitForDone();
    QVERIFY(static_cast<CoverImageResponse *>(response)->isFinished());

    QQuickTextureFactory *factory = response->textureFactory();
    QVERIFY(factory == nullptr);
    QVERIFY(!response->errorString().isEmpty());

    delete response;
}

void BridgeClientTest::coverImageProviderCancelDoesNotCrash() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString imagePath = tempDir.filePath(QStringLiteral("cancel.png"));
    QImage source(100, 100, QImage::Format_ARGB32);
    source.fill(Qt::green);
    QVERIFY(source.save(imagePath, "PNG"));

    // Cancelling before the worker runs still emits finished().
    {
        CoverImageResponse response(imagePath, QSize());
        QSignalSpy finishedSpy(&response, &QQuickImageResponse::finished);
        response.cancel();
        response.run();
        QCOMPARE(finishedSpy.count(), 1);
        QVERIFY(response.isFinished());
        QVERIFY(response.textureFactory() == nullptr);
    }

    // finished() may be emitted before anyone connects; wait for the worker so
    // that always happens here, and check that completion is still observable.
    CoverImageProvider provider;
    QQuickImageResponse *response = provider.requestImageResponse(imagePath, QSize());
    QVERIFY(response != nullptr);
    response->cancel();
    provider.waitForDone();
    QVERIFY(static_cast<CoverImageResponse *>(response)->isFinished());

    // After cancel, textureFactory may be null or valid — either is acceptable.
    delete response->textureFactory();
    delete response;
}

void BridgeClientTest::coverImageProviderUrlForPathFormat() {
    QCOMPARE(CoverImageProvider::urlForPath(QString()), QString());
    QCOMPARE(CoverImageProvider::urlForPath(QStringLiteral("")), QString());

    const QString url = CoverImageProvider::urlForPath(
        QStringLiteral("/srv/music/cover.jpg"));
    QCOMPARE(url, QStringLiteral("image://covers//srv/music/cover.jpg"));
    QCOMPARE(CoverImageProvider::urlForPath(QStringLiteral("/music/cover.jpg"), 42),
             QStringLiteral("image://covers//music/cover.jpg#v=42"));

    // Qt passes the fragment in the image id; only a trailing stamp is the
    // provider's, whatever else the path holds.
    QCOMPARE(CoverImageProvider::pathForId(QStringLiteral("/music/cover.jpg#v=42")),
             QStringLiteral("/music/cover.jpg"));
    QCOMPARE(CoverImageProvider::stampForId(QStringLiteral("/music/cover.jpg#v=42")), quint64(42));
    QCOMPARE(CoverImageProvider::pathForId(QStringLiteral("/music/#v=1/cover.jpg")),
             QStringLiteral("/music/#v=1/cover.jpg"));
    QCOMPARE(CoverImageProvider::stampForId(QStringLiteral("/music/#v=1/cover.jpg")), quint64(0));
    QCOMPARE(CoverImageProvider::pathForId(QStringLiteral("/music/a#b/cover.jpg")),
             QStringLiteral("/music/a#b/cover.jpg"));
}

void BridgeClientTest::coverImageProviderReadsTheFileOfAStampedId() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString imagePath = tempDir.filePath(QStringLiteral("cover.png"));
    QImage source(20, 10, QImage::Format_ARGB32);
    source.fill(Qt::blue);
    QVERIFY(source.save(imagePath, "PNG"));

    CoverImageProvider provider;
    std::unique_ptr<QQuickImageResponse> response(
        provider.requestImageResponse(imagePath + QStringLiteral("#v=7"), QSize()));
    provider.waitForDone();

    std::unique_ptr<QQuickTextureFactory> factory(response->textureFactory());
    QVERIFY2(factory != nullptr, qPrintable(response->errorString()));
    QCOMPARE(factory->image().size(), QSize(20, 10));
}

namespace {

// Loads `source` into a QML Image and returns the size it shows.
QSize shownImageSize(QObject *image, const QString &source) {
    // Image.Ready is 1, Image.Loading 2.
    image->setProperty("source", QUrl(source));
    const bool loaded = QTest::qWaitFor(
        [image]() { return image->property("status").toInt() != 2; }, 5000);
    if (!loaded || image->property("status").toInt() != 1) {
        return {};
    }
    return QSize(image->property("implicitWidth").toInt(), image->property("implicitHeight").toInt());
}

} // namespace

void BridgeClientTest::replacedCoverReloadsForANewStampButNotFromTheCache_data() {
    QTest::addColumn<QString>("folder");
    QTest::newRow("plain") << QStringLiteral("Album");
    QTest::newRow("braces") << QStringLiteral("Album [FLAC] {Label, 123}");
    QTest::newRow("url-delimiters") << QStringLiteral("Disc #1? %20");
}

void BridgeClientTest::replacedCoverReloadsForANewStampButNotFromTheCache() {
    QFETCH(QString, folder);
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QVERIFY(QDir(tempDir.path()).mkdir(folder));
    const QString coverPath = tempDir.filePath(folder + QStringLiteral("/cover.png"));
    const auto writeCover = [&coverPath](const QSize &size) {
        QImage image(size, QImage::Format_ARGB32);
        image.fill(Qt::green);
        // As artwork apply does: a new file renamed over the old one.
        const QString next = coverPath + QStringLiteral(".next.png");
        return image.save(next, "PNG") && std::rename(
            QFile::encodeName(next).constData(), QFile::encodeName(coverPath).constData()) == 0;
    };
    QVERIFY(writeCover(QSize(4, 3)));

    QQmlEngine engine;
    engine.addImageProvider(QStringLiteral("covers"), new CoverImageProvider);
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nImage { asynchronous: true; cache: true }", QUrl());
    std::unique_ptr<QObject> image(component.create());
    QVERIFY2(image != nullptr, qPrintable(component.errorString()));
    BridgeClient client;
    isolateBridgeClient(client);

    // The now-playing view, through the provider, and the library tree,
    // through a file URL, show the image of their stamp.
    const QList<std::function<QString(quint64)>> views{
        [&coverPath](quint64 stamp) { return CoverImageProvider::urlForPath(coverPath, stamp); },
        [&client, &coverPath](quint64 stamp) {
            return client.libraryThumbnailSource(coverPath, QString::number(stamp));
        },
    };
    for (const auto &url : views) {
        QVERIFY(writeCover(QSize(4, 3)));
        QCOMPARE(shownImageSize(image.get(), url(1)), QSize(4, 3));
        QVERIFY(writeCover(QSize(8, 6)));
        image->setProperty("source", QUrl());
        // The same URL comes from Qt's cache, as it did before stamps.
        QCOMPARE(shownImageSize(image.get(), url(1)), QSize(4, 3));
        // The scan gives the replaced file a new stamp, so a new URL.
        QCOMPARE(shownImageSize(image.get(), url(2)), QSize(8, 6));
    }
}

void BridgeClientTest::coverRevisionLinksKeepThePublishedLinkThroughABurst() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString linkDir = dir.filePath(QStringLiteral("cache/ferrous/mpris_art"));
    const QString cover = dir.filePath(QStringLiteral("cover.jpg"));
    QFile coverFile(cover);
    QVERIFY(coverFile.open(QIODevice::WriteOnly));
    coverFile.write("cover");
    coverFile.close();

    CoverRevisionLinks links(linkDir);
    QSignalSpy ready(&links, &CoverRevisionLinks::linkReady);
    QCOMPARE(links.linkFor(cover, 1), QString());
    QVERIFY(ready.wait(5000));
    const QString published = links.linkFor(cover, 1);
    QVERIFY(!published.isEmpty());

    // Six revisions arrive before any of their links reaches the UI: the
    // worker makes them all, more than the links it keeps.
    for (quint64 stamp = 2; stamp <= 7; ++stamp) {
        QCOMPARE(links.linkFor(cover, stamp), QString());
    }
    links.waitForDone();
    QVERIFY2(QFileInfo(published).isSymLink(), "the published link is still there");
    QFile readable(published);
    QVERIFY(readable.open(QIODevice::ReadOnly));
    QCOMPARE(readable.readAll(), QByteArray("cover"));

    // The newest link reaches the UI and replaces it; the next revision's
    // cleanup may then remove the old one.
    QTRY_VERIFY_WITH_TIMEOUT(!links.pending(), 5000);
    const QString newest = links.linkFor(cover, 7);
    QVERIFY(!newest.isEmpty() && newest != published);
    QCOMPARE(links.linkFor(cover, 8), QString());
    QVERIFY(ready.wait(5000));
    QVERIFY(!QFileInfo(published).exists() && !QFileInfo(published).isSymLink());
    QVERIFY(QFileInfo(newest).isSymLink());
}

void BridgeClientTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// Stop and Clear unloads the track, but the backend's analysis of it may
// still send columns: with no track loaded they are no one's, and dropped,
// so that they never draw on the pane at rest. The next track's columns
// pass, also those that come before its snapshot.
void BridgeClientTest::spectrogramColumnsOfAClearedTrackAreDropped() {
    BridgeClient client;
    isolateBridgeClient(client);
    acceptCommands(client);
    QQuickWindow window;
    window.resize(320, 100);
    SpectrogramItem pane(window.contentItem());
    pane.setWidth(320);
    pane.setHeight(100);
    client.registerSpectrogramItem(&pane, 0);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(client.m_spectrogramActive);
    QSignalSpy channels(&client, &BridgeClient::precomputedSpectrogramChannelsReady);
    const auto feed = [&client](int columns, int start, quint64 token, quint64 generation, bool reset) {
        QVERIFY(client.parsePrecomputedSpectrogramFrame(
            spectrogramFrame(1, columns, start, token, generation, reset)).valid);
    };
    client.processBinarySnapshot(trackWithoutMetadata(QStringLiteral("/fixture/a.flac"), 3));
    feed(40, 0, 3, 1, true);
    QVERIFY(pane.m_precomputedReady);

    // Stop and Clear unloads the track and clears the lanes' columns.
    client.processBinarySnapshot(trackWithoutMetadata(QString(), 0, 0));
    QCOMPARE(client.m_currentTrackToken, quint64(0));
    pane.clearPrecomputed();
    channels.clear();
    feed(40, 40, 3, 1, false);
    feed(0, 0, 3, 2, true);
    feed(40, 0, 3, 2, false);
    QCOMPARE(pane.m_ring.committedBytes(), qint64(0));
    QVERIFY(!pane.m_precomputedReady);
    QCOMPARE(channels.size(), 0);

    // The next track's, before its snapshot tells of it, and after.
    feed(0, 0, 4, 3, true);
    feed(40, 0, 4, 3, false);
    QVERIFY(pane.m_precomputedReady);
    QVERIFY(pane.m_ring.committedBytes() > 0);
    QCOMPARE(channels.size(), 2);
    client.processBinarySnapshot(trackWithoutMetadata(QStringLiteral("/fixture/b.flac"), 4));
    feed(40, 40, 4, 3, false);
    QCOMPARE(channels.size(), 3);
    client.unregisterSpectrogramItem(&pane);
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    // Bridge construction starts library workers; keep scans and tag operations
    // independent of saved application data and concurrent test processes.
    // Each test also gets user directories of its own; see init().
    QTemporaryDir testStorage;
    if (!testStorage.isValid()) return 1;
    qputenv("XDG_DATA_HOME", QFile::encodeName(testStorage.filePath("data")));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(testStorage.filePath("config")));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(testStorage.filePath("cache")));
    keepGStreamerRegistryIn(testStorage.path());
    // The clients' file manager is the one guessed from $XDG_CURRENT_DESKTOP,
    // not the one that this desktop's xdg-mime names.
    BridgeClient::setFileBrowserNameDetector(nullptr);
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    BridgeClientTest test(testStorage.path());
    return QTest::qExec(&test, argc, argv);
}

#include "tst_bridge_client.moc"
