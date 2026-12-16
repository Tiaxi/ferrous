// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QMetaType>
#include <QVector>
#include <array>
#include <limits>

namespace BinaryBridgeCodec {

constexpr quint32 kSnapshotMagic = 0xFE550001u;

// A command is a u16 id, a u32 payload length, and the payload. Strings in
// it, and in every frame from Rust, are a u32 byte length and UTF-8; lists
// of strings or indices start with a u32 count. The payload bound matches
// MAX_COMMAND_PAYLOAD_BYTES in src/frontend_bridge/ffi.rs. An encoder
// returns an empty array for a command over it.
constexpr qsizetype kCommandHeaderBytes = 6;
constexpr quint32 kMaxCommandPayloadBytes = 8u * 1024u * 1024u;

enum SnapshotSection : quint16 {
    SectionPlayback = 1u << 0,
    SectionQueue = 1u << 1,
    SectionLibraryMeta = 1u << 2,
    SectionReservedLibraryTree = 1u << 3,
    SectionMetadata = 1u << 4,
    SectionSettings = 1u << 5,
    // An error for the user: a u8 ErrorCategory, a u8 ErrorSeverity, the
    // subject (a file or folder path, or empty), the message, the system's
    // text (or empty), which Recent Issues shows apart, and a u8, 1 if the
    // subject is a track that failed to play. Laid out by
    // encode_error_section in src/frontend_bridge/ffi.rs.
    SectionError = 1u << 6,
    SectionStopped = 1u << 7,
    SectionLastFm = 1u << 8,
    // The answer to CmdSaveState: the u32 request ID that CmdSaveState
    // carried, a u8, 1 if the save succeeded, then what it could not save as
    // QuitSaveSubject bits, a u8 count of reasons (at most
    // QuitSaveReasonsMax), each a u8 QuitSaveCause and a string with the
    // folder it concerns (empty for none), and a string with the system's
    // text, one line for each failed save; 0, no reasons and empty for a
    // save that succeeded. Laid out by encode_state_saved_event in
    // src/frontend_bridge/ffi.rs.
    SectionStateSaved = 1u << 9,
    // The queue change the user can undo, and the rows the latest undo
    // brought back; every snapshot carries it. The layout is described at
    // SECTION_QUEUE_UNDO in src/frontend_bridge/ffi.rs.
    SectionQueueUndo = 1u << 10,
    // The window layout saved in the settings, sent once at startup, laid
    // out as CmdSetWindowLayout's payload, then the queue's column widths
    // as CmdSetQueueColumnWidths lays them out.
    SectionWindowLayout = 1u << 11,
    // The queue rows marked to play next: the u64 queue revision the rows
    // belong to, then a u32 count of u32 rows, in the order they play. It
    // comes when the marks change, and with every queue section.
    SectionPlayNext = 1u << 12,
    // The rows of the queue a Find in Queue query found, in a packet of its
    // own: the u32 seq of the query, the u64 queue revision the rows belong
    // to, the best row (UINT32_MAX for none), then a u32 count of u32 rows,
    // ascending.
    SectionQueueSearch = 1u << 13,
    // A u8 PlaylistSaveResult, then a diagnostic string for a write error.
    SectionPlaylistSaved = 1u << 14,
};

// What part of Ferrous an error concerns. Mirrors ErrorCategory in
// src/frontend_bridge/errors.rs; ui/qml/logic/ErrorUtils.js names them.
enum ErrorCategory : quint8 {
    ErrorCategorySystem = 0,
    ErrorCategoryPlayback = 1,
    ErrorCategoryLibrary = 2,
    ErrorCategoryAnalysis = 3,
    ErrorCategoryTags = 4,
    ErrorCategoryLastFm = 5,
    ErrorCategorySettings = 6,
    ErrorCategoryLast = ErrorCategorySettings,
};

// Mirrors ErrorSeverity in src/frontend_bridge/errors.rs.
enum ErrorSeverity : quint8 {
    ErrorSeverityWarning = 0,
    ErrorSeverityError = 1,
};

// What a failed save before quitting could not save, a bit each. Mirrors
// QUIT_SAVE_* in src/frontend_bridge/quit_failure.rs.
enum QuitSaveSubject : quint8 {
    QuitSaveSettings = 1u << 0,
    QuitSaveQueue = 1u << 1,
    QuitSaveScrobbles = 1u << 2,
    QuitSaveSubjectsAll = QuitSaveSettings | QuitSaveQueue | QuitSaveScrobbles,
};

// Why a save before quitting failed. Mirrors SaveCause in
// src/save_cause.rs.
enum QuitSaveCause : quint8 {
    QuitSaveCauseOther = 0,
    QuitSaveCausePermission = 1,
    QuitSaveCauseReadOnlyFileSystem = 2,
    QuitSaveCauseNoSpace = 3,
    QuitSaveCauseBusy = 4,
    QuitSaveCauseNotLoaded = 5,
    QuitSaveCauseLast = QuitSaveCauseNotLoaded,
};

// The most reasons an answer to CmdSaveState carries. Mirrors
// QUIT_SAVE_REASONS_MAX in src/frontend_bridge/quit_failure.rs.
constexpr int QuitSaveReasonsMax = 3;

// Why saves before quitting failed in one folder: a QuitSaveCause, and the
// folder, empty when no folder is to blame.
struct QuitSaveReason {
    quint8 cause{QuitSaveCauseOther};
    QString folder;

    bool operator==(const QuitSaveReason &) const = default;
};

// Queue commands that name rows (CmdPlayAt, CmdSelectQueue, CmdRemoveAt,
// CmdMoveQueue, CmdRemoveMany, CmdMoveQueueRows) start with the u64 queue
// revision the rows showed, so the backend can carry them across edits made
// since. CmdSelectQueue then has the u64 serial that the queue section echoes
// once the backend has handled it.
enum CommandId : quint16 {
    CmdPlay = 1,
    CmdPause = 2,
    CmdStop = 3,
    CmdNext = 4,
    CmdPrevious = 5,
    CmdSetVolume = 6,
    CmdSeek = 7,
    CmdPlayAt = 8,
    CmdSelectQueue = 9,
    CmdRemoveAt = 10,
    CmdMoveQueue = 11,
    CmdClearQueue = 12,
    CmdAddTrack = 13,
    CmdPlayTrack = 14,
    CmdReplaceAlbum = 15,
    CmdAppendAlbum = 16,
    CmdReplaceAlbumByKey = 17,
    CmdAppendAlbumByKey = 18,
    CmdReplaceArtistByKey = 19,
    CmdAppendArtistByKey = 20,
    CmdAddRoot = 21,
    CmdRemoveRoot = 22,
    CmdRescanRoot = 23,
    CmdRescanAll = 24,
    CmdSetRepeatMode = 25,
    CmdSetShuffle = 26,
    CmdSetDbRange = 27,
    CmdSetLogScale = 28,
    CmdSetShowFps = 29,
    CmdSetLibrarySortMode = 30,
    CmdSetFftSize = 31,
    CmdSetSpectrogramViewMode = 32,
    CmdRequestSnapshot = 33,
    CmdShutdown = 34,
    CmdSetNodeExpanded = 35,
    CmdSetSearchQuery = 36,
    CmdReplaceAllTracks = 37,
    CmdAppendAllTracks = 38,
    CmdSetSystemMediaControls = 39,
    CmdSetLastFmScrobblingEnabled = 40,
    CmdBeginLastFmAuth = 41,
    CmdCompleteLastFmAuth = 42,
    CmdDisconnectLastFm = 43,
    CmdSetViewerFullscreenMode = 44,
    CmdRenameRoot = 45,
    CmdApplyAlbumArt = 46,
    CmdRefreshEditedPaths = 47,
    CmdReplaceRootByPath = 48,
    CmdAppendRootByPath = 49,
    CmdSetSpectrogramDisplayMode = 50,
    CmdSetSpectrogramCrosshair = 51,
    CmdSetSpectrogramScale = 52,
    CmdToggleChannelMute = 53,
    CmdSoloChannel = 54,
    CmdSetChannelButtonsVisibility = 55,
    CmdSetSpectrogramZoomEnabled = 56,
    CmdSetSpectrogramZoomLevel = 57,
    CmdSetSpectrogramWidgetWidth = 58,
    CmdSetPreventDisplaySleepInFullscreen = 59,
    CmdSetLibraryViewState = 60,
    CmdShowTrackInLibrary = 61,
    // 62 was CmdRefreshRenamedPaths; renames now reach the bridge through its rename gate.
    CmdRemoveMany = 63,
    CmdSetSpectrogramActive = 64,
    CmdSetShowLevelMeter = 65,
    // Payload: a u32 request ID, echoed in SectionStateSaved.
    CmdSaveState = 66,
    CmdSetLibraryWatchEnabled = 67,
    // Payload: the u64 offer ID of SectionQueueUndo. The backend refuses,
    // with an error, an ID it no longer offers.
    CmdUndoQueueChange = 68,
    // Library rows to queue as one change; see encodeCommandQueueLibraryItems.
    CmdQueueLibraryItems = 69,
    // Rows to move together; see encodeCommandMoveQueueRows.
    CmdMoveQueueRows = 70,
    // The main window's layout; see encodeCommandWindowLayout.
    CmdSetWindowLayout = 71,
    // The queue's resized column widths and the generation of the request,
    // which SectionSettings echoes; see encodeCommandQueueColumnWidths.
    CmdSetQueueColumnWidths = 72,
    // Whether the spectrogram shows only the audible band of the track's
    // rate family (u8); changing it restarts the analysis session.
    CmdSetSpectrogramFrequencyCap = 73,
    // Pause (1) or resume (0) Last.fm scrobbling until the app quits (u8).
    CmdSetLastFmScrobblingPaused = 74,
    // Whether the status bar shows the scrobble progress indicator (u8).
    CmdSetLastFmShowScrobbleProgress = 75,
    // Whether a viewer over the whole screen shows its title strip when the
    // pointer moves (u8).
    CmdSetShowFullscreenTitleStrip = 76,
    // Whether the spectrogram's default zoom stretches a track shorter than
    // the view to its width (u8).
    CmdSetStretchShortTracks = 77,
    // Where the centered spectrogram's view is, for the analysis to decode;
    // see encodeCommandSpectrogramViewAnchor.
    CmdSetSpectrogramViewAnchor = 78,
    // Payload: the u64 redo ID of SectionQueueUndo. The backend refuses,
    // with an error, an ID it no longer offers.
    CmdRedoQueueChange = 79,
    // The shortcuts of every action the user changed and the generation of
    // the request, which SectionSettings echoes; see
    // encodeCommandKeyboardShortcuts.
    CmdSetKeyboardShortcuts = 80,
    // How ReplayGain levels playback; see encodeCommandReplayGain.
    CmdSetReplayGain = 81,
    // Whether the status bar shows the gain ReplayGain applies (u8), rather
    // than only the tooltip of the track's format.
    CmdSetShowReplayGainInStatusBar = 82,
    // Mark queue rows to play next, or unmark them when every one is
    // marked: the u64 queue revision and a u32 count of u32 rows; see
    // encodeCommandTogglePlayNext.
    CmdTogglePlayNext = 83,
    // Unmark every queue row marked to play next. No payload.
    CmdClearPlayNext = 84,
    // Play a row Find in Queue found, as a jump within the shuffle's round:
    // the u64 queue revision and the u32 row, as CmdPlayAt.
    CmdJumpTo = 85,
    // Find in Queue's query: the u32 seq that SectionQueueSearch echoes,
    // then the query; see encodeCommandQueueSearch.
    CmdSetQueueSearchQuery = 86,
    // Whether a track too short to scrobble is sent to Last.fm as now
    // playing (u8).
    CmdSetLastFmNowPlayingShortTracks = 87,
    // Whether a scrobble is sent to Last.fm once its play ends rather than
    // as soon as the play qualifies (u8).
    CmdSetLastFmSendScrobblesAtPlayEnd = 88,
    // u64 play serial, u8 enabled.
    CmdSetStopAfterCurrent = 89,
    // The displayed queue revision (u64) and the destination path.
    CmdSaveQueueAsPlaylist = 90,
    // Two UTF-8 strings (ID and display name, empty for the default), then
    // whether to pause if the device disconnects (u8).
    CmdSetAudioOutput = 91,
    // u32 LE: mode (0 ordinary, 2 Pan, 3 Phase), first and second channel, reserved.
    CmdSetSpectralPlot = 92,
    CmdSetFrequencyLegend = 93,
    // u64 track token followed by the one-based u32 audio track.
    CmdSelectAudioTrack = 94,
    CmdSetIncludeVideos = 95,
    // u64 gesture ID, f64 signed rate, u64 track token, f64 origin seconds.
    CmdBeginScrub = 96,
    CmdScrubRate = 97, // ID and rate
    CmdEndScrub = 98,  // ID only
    CmdSetChannelLevel = 99, // u64 track token, u8 channel, u8 attenuation in half-dB steps
    CmdResetChannelLevels = 100, // u64 track token
    CmdSetMoggMode = 101, // u64 track token, u8 automatic
    CmdSetChannelPan = 102, // u64 track token, u8 channel, i8 pan
    CmdResetChannelPans = 103, // u64 track token
    CmdSetPlaybackMarker = 104, // u64 track token, optional f64 seconds (absent clears)
    CmdTogglePlayPause = 105,
};

enum PlaylistSaveResult : quint8 {
    PlaylistSaved = 0,
    PlaylistQueueChanged = 1,
    PlaylistWriteFailed = 2,
};

// How ReplayGain levels playback. Mirrors ReplayGainMode in
// src/playback/replay_gain.rs.
enum ReplayGainMode : quint8 {
    ReplayGainOff = 0,
    ReplayGainTrack = 1,
    ReplayGainAlbum = 2,
    // The album gain, but the track gain for a track that shuffle picked.
    ReplayGainAuto = 3,
};

// How the gain ReplayGain applies to the current track was chosen. Mirrors
// GainSource in src/playback/replay_gain.rs; 0 is none, while ReplayGain is
// off or before the track's audio plays.
enum ReplayGainSource : quint8 {
    ReplayGainSourceNone = 0,
    // The track gain, in Track mode or as Auto mode chose it.
    ReplayGainSourceTrack = 1,
    // The album gain, in Album mode or as Auto mode chose it.
    ReplayGainSourceAlbum = 2,
    // The track gain, where the album gain was chosen but the file has none.
    ReplayGainSourceTrackWithoutAlbum = 3,
    // The gain for files without gain tags.
    ReplayGainSourceUntagged = 4,
    ReplayGainSourceLast = ReplayGainSourceUntagged,
};

// The gain Auto mode chose for the current track. Mirrors GainChoice in
// src/playback/replay_gain.rs; 0 is none, in the other modes.
enum ReplayGainChoice : quint8 {
    ReplayGainChoiceNone = 0,
    // The track gain: shuffle picked the track.
    ReplayGainChoiceTrack = 1,
    // The album gain: shuffle did not pick the track.
    ReplayGainChoiceAlbum = 2,
    ReplayGainChoiceLast = ReplayGainChoiceAlbum,
};

// The lowest and highest ReplayGain preamp and gain for files without gain
// tags, in dB. Mirrors REPLAY_GAIN_DB_RANGE in src/playback/replay_gain.rs.
constexpr float kMinReplayGainDb = -15.0f;
constexpr float kMaxReplayGainDb = 15.0f;

// The narrowest and widest queue column the backend keeps, in logical
// pixels. Mirrors MIN_WIDTH and MAX_WIDTH in
// src/frontend_bridge/queue_columns.rs.
constexpr quint16 kMinQueueColumnWidth = 16;
constexpr quint16 kMaxQueueColumnWidth = 4096;

// The widths of the queue's resizable columns in logical pixels, 0 for the
// default.
struct QueueColumnWidths {
    quint16 artist{0};
    quint16 album{0};
    quint16 length{0};
    friend bool operator==(const QueueColumnWidths &, const QueueColumnWidths &) = default;
};

// The bounds of the keyboard shortcuts the backend keeps. Mirrors
// MAX_ID_BYTES, MAX_SEQUENCES_BYTES and MAX_ENTRIES in
// src/frontend_bridge/keyboard_shortcuts.rs.
constexpr qsizetype kMaxKeyboardShortcutIdBytes = 64;
constexpr qsizetype kMaxKeyboardShortcutSequencesBytes = 256;
constexpr qsizetype kMaxKeyboardShortcutEntries = 512;

// The changed shortcuts by action id: each a list of key sequences in
// QKeySequence::listToString's portable text, empty for none.
using KeyboardShortcuts = QMap<QString, QString>;

// Whether `id` can name an action: 1 to kMaxKeyboardShortcutIdBytes of
// a-z, 0-9 and _.
bool isValidKeyboardShortcutId(const QString &id);
// Whether `sequences` can be an action's shortcuts as the settings keep
// them: at most kMaxKeyboardShortcutSequencesBytes of UTF-8, without
// control characters, and without spaces at either end.
bool isValidKeyboardShortcutSequences(const QString &sequences);

// Where CmdQueueLibraryItems puts its tracks.
enum QueuePlacement : quint8 {
    QueuePlacementAppend = 0,
    // Replace the queue and start playing.
    QueuePlacementReplace = 1,
    // Before a row of the queue at a revision.
    QueuePlacementInsert = 2,
    // After the last row, marked to play next after the rows marked
    // already, as one change to undo.
    QueuePlacementPlayNext = 3,
};

// Where CmdMoveQueueRows moves its rows.
enum QueueRowsMove : quint8 {
    // Together, in their order, before a row (the row count for the end).
    QueueRowsMoveBefore = 0,
    // Each run of rows one row up or down; a run at the end stays.
    QueueRowsMoveUp = 1,
    QueueRowsMoveDown = 2,
};

// A library row for CmdQueueLibraryItems. Mirrors LibraryQueueItem in
// src/frontend_bridge/mod.rs.
struct LibraryQueueItem {
    enum Kind : quint8 {
        // Tracks, such as a track's or an album's paths.
        Paths = 0,
        // Every track of the artist with this tree key or name.
        Artist = 1,
        // Every track under this library root.
        Root = 2,
        // Every track of the album of artist `value` named `album`, each a
        // tree key or a name.
        Album = 3,
    };
    Kind kind{Paths};
    QStringList paths;
    QString value;
    QString album;

    bool operator==(const LibraryQueueItem &other) const = default;
};
using LibraryQueueItems = QVector<LibraryQueueItem>;

struct DecodedPlayback {
    bool present{false};
    int state{0};
    double positionSeconds{0.0};
    double durationSeconds{0.0};
    float volume{1.0f};
    int repeatMode{0};
    bool shuffleEnabled{false};
    bool stopAfterCurrent{false};
    quint32 audioTrack{0};
    int currentQueueIndex{-1};
    QString currentPath;
    quint64 mutedChannelsMask{0};
    quint64 soloedChannelsMask{0};
    QList<int> channelLevels;
    int panChannels{0};
    QList<int> channelPans;
    bool automaticMoggLayout{false};
    // Changes on every track change, also when the same file plays again.
    quint64 trackToken{0};
    // Serial of the last seek the engine is done with, and of the last one
    // it applied; the engine numbers seeks from 1 in the order it gets them.
    // The first snapshot with a new seekLandedSerial carries the landing
    // position.
    quint64 seekSerial{0};
    quint64 seekLandedSerial{0};
    // positionSeconds is where the pipeline was at this CLOCK_MONOTONIC time,
    // in nanoseconds; it advances from there in real time while
    // positionAdvancing is set. See PlaybackClock.
    qint64 positionSampledAtNs{0};
    bool positionAdvancing{false};
    quint64 scrubId{0};
    // The scrub tail carries the id and signed source seconds per second.
    double scrubRate{0.0};
    double playbackMarkerSeconds{-1.0};
    quint64 markerPlaySerial{0};
    // Advances whenever a play starts, also when the same file plays again
    // or a stopped track plays again, which keeps its trackToken.
    quint64 playSerial{0};
    // The gain ReplayGain applies to the track of replayGainTrackToken, or
    // ReplayGainSourceNone: the tag's gain (or the untagged gain), the
    // preamp and what plays, in dB, whether the peak lowered it, and the
    // gain Auto mode chose (ReplayGainChoice).
    int replayGainSource{ReplayGainSourceNone};
    float replayGainDb{0.0f};
    float replayGainPreampDb{0.0f};
    float replayGainAppliedDb{0.0f};
    bool replayGainPeakLimited{false};
    int replayGainAuto{ReplayGainChoiceNone};
    quint64 replayGainTrackToken{0};
};

struct DecodedQueueTrack {
    QString title;
    QString artist;
    QString album;
    QString coverPath;
    QString genre;
    int year{std::numeric_limits<int>::min()};
    int trackNumber{0};
    float lengthSeconds{-1.0f};
    QString path;
    // Changes when the image at coverPath is replaced; see
    // CoverImageProvider::urlForPath. Encoded after coverPath.
    quint64 coverStamp{0};
};

// The queue section: the whole queue, the row operations since an earlier
// revision, or word that the backend lost track of the queue and the client
// should ask for it whole. The layout is described in
// src/frontend_bridge/queue_relay.rs.
enum QueueSectionKind : quint8 {
    QueueFull = 0,
    QueueDelta = 1,
    QueueResync = 2,
};

enum QueueOpType : quint8 {
    // Insert `tracks` before row `index`.
    QueueOpInsert = 1,
    // Remove `count` rows from `index`.
    QueueOpRemove = 2,
    // Take row `index` out and put it back at `to`.
    QueueOpMove = 3,
    // Row `index` is now `tracks[0]`.
    QueueOpUpdate = 4,
    // Take the `count` rows from `index` on out and put them back, in their
    // order, from `to` on.
    QueueOpMoveRows = 5,
};

struct DecodedQueueOp {
    int type{0};
    int index{0};
    int count{0};
    int to{0};
    QVector<DecodedQueueTrack> tracks;
};

struct DecodedQueue {
    bool present{false};
    int kind{QueueFull};
    // The revision of the rows once the section is applied, and for a
    // delta, the revision it applies to.
    quint64 revision{0};
    quint64 baseRevision{0};
    int len{0};
    int selectedIndex{-1};
    // The serial of the last selection command the backend has handled.
    quint64 selectionSerial{0};
    double totalDurationSeconds{0.0};
    int unknownDurationCount{0};
    // The rows of a whole queue.
    QVector<DecodedQueueTrack> tracks;
    // The operations of a delta, in order.
    QVector<DecodedQueueOp> ops;
};

struct DecodedLibraryRoot {
    QString path;
    QString name;
    // Why the library does not watch the root for changes; empty if it does.
    QString unwatchedReason;
    // Whether that is expected, and not a problem to report.
    bool unwatchedExpected{false};
    // What the latest scan of the root could not do; empty if nothing.
    QString scanProblem;
    QJsonArray scanMessages;
    // The tracks that removing the root takes out of the library.
    int trackCount{0};
};

struct DecodedLibraryMeta {
    bool present{false};
    int rootCount{0};
    int trackCount{0};
    int artistCount{0};
    int albumCount{0};
    bool scanInProgress{false};
    int sortMode{0};
    QString lastError;
    QJsonArray lastErrorMessages;
    int rootsCompleted{0};
    int rootsTotal{0};
    int filesDiscovered{0};
    int filesProcessed{0};
    double filesPerSecond{0.0};
    double etaSeconds{-1.0};
    // The files the scan will have processed when it ends; -1 while the
    // scan cannot tell, as in the first scan of a folder.
    int filesTotal{-1};
    // Whether the backend has the library worker's library, rather than the
    // empty one it starts with: until then, no roots does not mean none.
    bool loaded{false};
    QStringList rootPaths;
    QVector<DecodedLibraryRoot> rootEntries;
};

// The view state a library tree was built with, which comes with the tree:
// the sections open in it, the saved selection, the saved top row and its
// offset, and the generation of the latest Show in Library.
struct DecodedLibraryView {
    bool present{false};
    QStringList expandedKeys;
    QString selectionKey;
    QString anchorKey;
    double anchorOffset{0.0};
    quint32 revealGeneration{0};
};

struct DecodedLibraryTree {
    DecodedLibraryView view;
    // The tree's rows, which LibraryTreeModel parses.
    QByteArray rows;
};

struct DecodedMetadata {
    bool present{false};
    QString sourcePath;
    QString title;
    QString artist;
    QString album;
    QString albumArtist;
    QString genre;
    int year{std::numeric_limits<int>::min()};
    int sampleRateHz{0};
    int bitrateKbps{0};
    int channels{0};
    QStringList channelLabels;
    QVariantList audioTracks;
    int bitDepth{0};
    QString formatLabel;
    int currentBitrateKbps{0};
    QString coverPath;
    quint64 coverStamp{0};
    int trackNumber{0};
    // The keys of the library tree rows that hold the track.
    QStringList treeKeys;
    // The path the library holds the track under; empty when it does not
    // have the track.
    QString libraryPath;
    // The tracks on the track's album when the backend knows them surely,
    // or 0.
    int trackTotal{0};
    // Whether coverPath is a folder image under a name that holds a cover,
    // such as cover.jpg, by the backend's rule (folder_cover): applying
    // artwork overwrites it. False for another folder image, which applying
    // adds a cover file beside, for embedded art and for none.
    bool coverNamed{false};
};

// The most tree rows a track is in: a library folder, an artist, an album
// and a section. More marks a malformed metadata section.
inline constexpr quint16 kMaxTrackTreeKeys = 4;

struct DecodedSettings {
    bool present{false};
    float volume{1.0f};
    int fftSize{8192};
    int spectrogramViewMode{0};
    int spectrogramDisplayMode{0};
    int viewerFullscreenMode{0};
    float dbRange{132.0f};
    bool logScale{false};
    bool showFps{false};
    bool showLevelMeter{false};
    int librarySortMode{0};
    bool systemMediaControlsEnabled{true};
    bool preventDisplaySleepInFullscreen{true};
    bool showSpectrogramCrosshair{false};
    bool showSpectrogramScale{false};
    bool showFrequencyLegend{true};
    int channelButtonsVisibility{1};
    bool spectrogramZoomEnabled{true};
    bool libraryWatchEnabled{true};
    bool includeVideos{false};
    bool spectrogramFrequencyCap{false};
    bool lastFmShowScrobbleProgress{true};
    bool showFullscreenTitleStrip{false};
    bool stretchShortTracks{true};
    // Whether the section ended with the queue's column widths, which
    // older backends do not send, and the generation of the latest widths
    // the UI sent that the backend had taken.
    bool hasQueueColumnWidths{false};
    QueueColumnWidths queueColumnWidths;
    quint32 queueColumnWidthsGeneration{0};
    // Whether the section ended with the count of volume requests the
    // backend had taken, which older backends do not send, and the count:
    // every SetVolume command it took.
    bool hasVolumeRequestsTaken{false};
    quint64 volumeRequestsTaken{0};
    // Whether the section ended with the keyboard shortcuts, which older
    // backends do not send, the shortcuts, and the generation of the latest
    // ones the UI sent that the backend had taken.
    bool hasKeyboardShortcuts{false};
    KeyboardShortcuts keyboardShortcuts;
    quint32 keyboardShortcutsGeneration{0};
    // The ReplayGain settings, as CmdSetReplayGain lays them out, and
    // whether the status bar shows the gain; older backends send none.
    bool hasReplayGain{false};
    int replayGainMode{ReplayGainOff};
    float replayGainPreampDb{0.0f};
    float replayGainUntaggedDb{0.0f};
    bool showReplayGainInStatusBar{true};
    // Whether a track too short to scrobble is sent to Last.fm as now
    // playing; older backends send none.
    bool lastFmNowPlayingShortTracks{true};
    bool lastFmSendScrobblesAtPlayEnd{false};
    QString audioOutputId;
    QString audioOutputName;
    bool pauseOnOutputDisconnect{true};
    QVariantList audioDevices;
};

// What the scrobble progress indicator shows. Mirrors ScrobbleIndicatorState
// in src/frontend_bridge/mod.rs; the decoder refuses a state past
// ScrobbleStateLast.
enum ScrobbleState : quint8 {
    // Nothing is playing.
    ScrobbleStateIdle = 0,
    // Listening towards the scrobble point.
    ScrobbleStateListening = 1,
    // At the scrobble point; Last.fm has not answered yet.
    ScrobbleStateSending = 2,
    ScrobbleStateAccepted = 3,
    // Last.fm ignored the scrobble, or refused the request.
    ScrobbleStateFailed = 4,
    // Last.fm could not be reached; the scrobble is queued.
    ScrobbleStateWaiting = 5,
    // The play cannot be scrobbled; see ScrobbleIneligibility.
    ScrobbleStateIneligible = 6,
    // Scrobbling was paused during the play or the account was disconnected after it qualified.
    ScrobbleStateSkipped = 7,
    // At the scrobble point; the scrobble is queued and is sent once the
    // play ends.
    ScrobbleStateQueued = 8,
    ScrobbleStateLast = ScrobbleStateQueued,
};

// Why a play cannot be, or was not, scrobbled. Mirrors ScrobbleIneligibility in
// src/frontend_bridge/mod.rs.
enum ScrobbleIneligibility : quint8 {
    ScrobbleIneligibilityNone = 0,
    // 30 seconds or shorter.
    ScrobbleIneligibilityTooShort = 1,
    // Without an artist or a title.
    ScrobbleIneligibilityMissingTags = 2,
    // The play ended, by the end of the track or a stop, before the
    // listening reached the scrobble point. Sent only while playback is
    // stopped after it; a seek never decides it.
    ScrobbleIneligibilityEndedEarly = 3,
    ScrobbleIneligibilityLast = ScrobbleIneligibilityEndedEarly,
};

// Mirrors StatusKind in src/lastfm/status.rs, whose bridge tests compare
// the two: what the Last.fm page's status line tells. The decoder refuses
// a kind past LastFmStatusLast.
enum LastFmStatusKind : quint8 {
    LastFmStatusNone = 0,
    LastFmStatusNotConfigured = 1,
    // Completing the connection was asked for when none was begun.
    LastFmStatusNoPendingConnection = 2,
    // The keyring has no session key for the saved account.
    LastFmStatusSessionKeyMissing = 3,
    // The keyring couldn't give the key; the reason is empty when the
    // keyring's own would name the account.
    LastFmStatusSessionKeyUnreadable = 4,
    LastFmStatusSessionKeyNotSaved = 5,
    // Disconnected, but the key stays in the keyring.
    LastFmStatusSessionKeyNotRemoved = 6,
    // The text is the artist, the title the title.
    LastFmStatusNowPlaying = 7,
    // A request failed; see LastFmRequestFailure.
    LastFmStatusRequestFailed = 8,
    // Last.fm refused a request; its scrobbles stay queued.
    LastFmStatusScrobblesStayQueued = 9,
    // A flush failed for a while, and is tried again after the delay.
    LastFmStatusRetrying = 10,
    // The daily scrobble limit; tried again after the delay.
    LastFmStatusDailyLimitReached = 11,
    // Last.fm no longer accepts the session.
    LastFmStatusSessionExpired = 12,
    LastFmStatusScrobblesSent = 13,
    // The count Last.fm ignored for good, the first with the code and text.
    LastFmStatusScrobblesIgnored = 14,
    LastFmStatusLast = LastFmStatusScrobblesIgnored,
};

// Mirrors RequestFailureKind in src/lastfm/status.rs: why a request to
// Last.fm failed.
enum LastFmRequestFailure : quint8 {
    LastFmRequestFailureNone = 0,
    // No reply came; the text is the system's reason.
    LastFmRequestFailureUnreachable = 1,
    // The code is the HTTP status.
    LastFmRequestFailureHttpError = 2,
    // The code is Last.fm's error code, the text its message.
    LastFmRequestFailureApiError = 3,
    // A reply that isn't what Last.fm sends.
    LastFmRequestFailureInvalidReply = 4,
    // The code is the HTTP status, the text why the reply couldn't be read.
    LastFmRequestFailureUnreadableReply = 5,
    LastFmRequestFailureLast = LastFmRequestFailureUnreadableReply,
};

// Mirrors QueueLoadProblemKind in src/lastfm/status.rs: why the scrobbles
// saved at startup couldn't be read.
enum LastFmQueueLoadProblem : quint8 {
    LastFmQueueLoadNone = 0,
    // The file was moved aside, to the path.
    LastFmQueueLoadMovedAside = 1,
    // The file at the path couldn't be read, for the reason.
    LastFmQueueLoadUnreadable = 2,
    LastFmQueueLoadLast = LastFmQueueLoadUnreadable,
};

// Last.fm's status as the backend sends it: a kind and its values, never a
// sentence. Values a kind hasn't are 0 or empty.
struct DecodedLastFmStatus {
    int kind{LastFmStatusNone};
    int failure{LastFmRequestFailureNone};
    // The HTTP status, Last.fm's error code, or its ignore code.
    qint32 code{0};
    // Scrobbles Last.fm ignored.
    quint32 count{0};
    // When the flush is tried again.
    quint32 delayMs{0};
    // The reason the system, the keyring or Last.fm gave, or the artist.
    QString text;
    QString title;
    int queueLoadProblem{LastFmQueueLoadNone};
    QString queueLoadPath;
    QString queueLoadReason;
    // Whether the queued scrobbles couldn't be saved, to the path, for the
    // reason.
    bool queueSaveFailed{false};
    QString queueSavePath;
    QString queueSaveReason;
};

struct DecodedLastFm {
    bool present{false};
    bool enabled{false};
    bool buildConfigured{false};
    int authState{0};
    // The queued scrobbles that wait to be sent: a scrobble on its way to
    // Last.fm for the first time is not one of them.
    int pendingScrobbleCount{0};
    QString username;
    DecodedLastFmStatus status;
    QString authUrl;
    // Whether scrobbling is paused for this run of the app.
    bool scrobblingPaused{false};
    // The scrobble progress of the current play, as the scrobbler counts
    // it; see ScrobbleState.
    int scrobbleState{ScrobbleStateIdle};
    int scrobbleIneligibility{ScrobbleIneligibilityNone};
    quint32 scrobbleListenedMs{0};
    // The scrobble point; 0 while the track's length is unknown.
    quint32 scrobbleThresholdMs{0};
    // Why the scrobble is waiting or failed.
    QString scrobbleMessage;
    // How many queued scrobbles this run of the app dropped unsent, because
    // Last.fm no longer accepts them or the queue was full.
    quint32 droppedScrobbleCount{0};
};

// Mirrors QueueUndoKind in src/frontend_bridge/queue_undo.rs, whose tests
// compare the two. The decoder refuses a kind past QueueUndoLast.
enum QueueUndoKind : quint8 {
    QueueUndoNone = 0,
    QueueUndoCleared = 1,
    QueueUndoRemoved = 2,
    QueueUndoReplaced = 3,
    QueueUndoMoved = 4,
    // Rows added or inserted.
    QueueUndoAdded = 5,
    // Rows added and marked to play next.
    QueueUndoPlayedNext = 6,
    QueueUndoLast = QueueUndoPlayedNext,
};

struct DecodedQueueUndo {
    bool present{false};
    // 0 when there is nothing to undo.
    quint64 offerId{0};
    int kind{QueueUndoNone};
    // The undone change the user can redo, 0 for none, and its kind.
    quint64 redoId{0};
    int redoKind{QueueUndoNone};
    // The offer the latest undo restored, or the latest redo made again, 0
    // for none; the queue revision it left; and the rows it brought back or
    // moved, as ascending (start, count) pairs.
    quint64 restoredId{0};
    quint64 restoredRevision{0};
    QVector<QPair<int, int>> restoredRanges;
};

// The main window's layout, as src/frontend_bridge/window_layout.rs saves it.
struct WindowLayout {
    bool hasGeometry{false};
    qint32 x{0};
    qint32 y{0};
    quint32 width{0};
    quint32 height{0};
    bool maximized{false};
    // Negative for the default.
    float sidebarWidthRatio{-1.0F};
    // Negative for the default.
    float queueHeightRatio{-1.0F};
    quint8 visualizationMode{0};
    bool followCurrentTrack{true};
    // View › Lock Panes: the seams between the panes are not dragged.
    bool panesLocked{false};
};

struct DecodedPlayNext {
    bool present{false};
    // The queue revision the rows belong to.
    quint64 revision{0};
    // The rows marked to play next, in the order they play.
    QVector<int> rows;
};

struct DecodedQueueSearch {
    bool present{false};
    // The seq of the query the rows answer.
    quint32 seq{0};
    // The queue revision the rows belong to.
    quint64 revision{0};
    // The rows found, ascending.
    QVector<int> rows;
    // The row of `rows` that answers the query best, as global search
    // ranks tracks; -1 when none were found.
    int bestRow{-1};
};

struct DecodedSnapshot {
    quint16 sectionMask{0};
    bool hasStopped{false};
    QString errorMessage;
    QJsonObject errorText;
    quint8 errorCategory{ErrorCategorySystem};
    quint8 errorSeverity{ErrorSeverityError};
    QString errorSubject;
    // The system's text for the error, shown apart from its message.
    QString errorDetail;
    // Whether the error's subject is a track that failed to play.
    bool errorFailedToPlay{false};
    bool hasStateSaved{false};
    quint32 stateSaveRequestId{0};
    bool stateSaved{false};
    // QuitSaveSubject bits, why, once for each folder and cause, and the
    // system's text; for a save that failed.
    quint8 stateSaveSubjects{0};
    QList<QuitSaveReason> stateSaveReasons;
    QString stateSaveDetail;
    quint8 playlistResult{PlaylistSaved};
    QString playlistDetail;
    bool hasWindowLayout{false};
    WindowLayout windowLayout;
    // The queue's column widths, sent with the window layout.
    QueueColumnWidths windowLayoutQueueColumns;
    // The changed keyboard shortcuts the settings had at startup.
    KeyboardShortcuts windowLayoutKeyboardShortcuts;
    DecodedPlayback playback;
    DecodedQueue queue;
    DecodedLibraryMeta library;
    DecodedMetadata metadata;
    DecodedSettings settings;
    DecodedLastFm lastfm;
    DecodedQueueUndo queueUndo;
    DecodedPlayNext playNext;
    DecodedQueueSearch queueSearch;
};

enum SearchRowType : quint8 {
    SearchRowArtist = 1,
    SearchRowAlbum = 2,
    SearchRowTrack = 3,
};

struct DecodedSearchRow {
    QString matchDetail;
    int rowType{0};
    float score{0.0f};
    int year{std::numeric_limits<int>::min()};
    int trackNumber{0};
    int count{0};
    float lengthSeconds{-1.0f};
    QString label;
    QString artist;
    QString album;
    QString rootLabel;
    QString genre;
    QString coverPath;
    quint64 coverStamp{0};
    QString artistKey;
    QString albumKey;
    QString sectionKey;
    QString trackKey;
    QString trackPath;
};

struct DecodedSearchResults {
    quint32 seq{0};
    quint32 totals[3]{0, 0, 0};
    // Version 6: when the query found nothing, a spelling correction of it
    // that finds something, or empty.
    QString suggestion;
    // Version 7: the rows of the same query, answered before, searched
    // again because the library changed (#1045).
    bool refresh{false};
    QVector<DecodedSearchRow> rows;
};

QByteArray encodeCommandNoPayload(quint16 cmdId);
QByteArray encodeCommandU8(quint16 cmdId, quint8 value);
QByteArray encodeCommandI32(quint16 cmdId, qint32 value);
QByteArray encodeCommandU32(quint16 cmdId, quint32 value);
QByteArray encodeCommandU64(quint16 cmdId, quint64 value);
inline constexpr int ChannelSilence = 121; // below -60 dB
QByteArray encodeMoggMode(quint64 token, bool automatic);
QByteArray encodeChannelPan(quint64 token, quint8 channel, qint8 pan);
QByteArray encodeChannelLevel(quint64 token, quint8 channel, quint8 level);
QByteArray encodeCommandSelectAudioTrack(quint64 token, quint32 number);
QByteArray encodeCommandStopAfterCurrent(quint64 playSerial, bool enabled);
QByteArray encodeCommandF32(quint16 cmdId, float value);
QByteArray encodeCommandF64(quint16 cmdId, double value);
QByteArray encodePlaybackMarker(quint64 trackToken, double seconds);
QByteArray encodeScrub(CommandId command, quint64 id, double rate = 0.0,
                       quint64 trackToken = 0, double origin = 0.0);
// CmdSetSpectrogramViewAnchor: the u64 token of the track the view is of, a
// u8 that is 1 for a view the user moved away from the playhead and 0 for
// one that follows it, and the f64 seconds the moved view is centred on (0
// when it follows). A `centerSeconds` that is NaN follows the playhead.
QByteArray encodeCommandSpectrogramViewAnchor(quint64 trackToken, double centerSeconds);
QByteArray encodeCommandAudioOutput(const QString &id, const QString &name, bool pause);
// CmdSetReplayGain: the u8 mode (ReplayGainMode), then the f32 preamp and the
// f32 gain for files without gain tags, in dB.
QByteArray encodeCommandReplayGain(quint8 mode, float preampDb, float untaggedDb);
QByteArray encodeCommandString(quint16 cmdId, const QString &value);
QByteArray encodeCommandStringPair(quint16 cmdId, const QString &first, const QString &second);
// CmdApplyAlbumArt: the track and artwork paths, then the opaque search revision.
QByteArray encodeCommandApplyAlbumArt(const QString &trackPath, const QString &artworkPath,
                                      const QString &revision);
QByteArray encodeCommandStringBool(quint16 cmdId, const QString &value, bool flag);
QByteArray encodeCommandLibraryViewState(
    quint16 cmdId,
    const QString &selectionKey,
    const QString &anchorKey,
    float anchorOffset);
// CmdSetSearchQuery: the u32 seq, the query, then the u32 limits of the
// artists, albums and tracks shown; 0 for the backend's default.
QByteArray encodeCommandSearchQuery(quint16 cmdId, quint32 seq, const QString &query,
                                    const std::array<quint32, 3> &limits = {});
QByteArray encodeCommandSaveQueueAsPlaylist(quint64 revision, const QString &path);
// CmdSetQueueSearchQuery: the u32 seq, then the query.
QByteArray encodeCommandQueueSearch(quint32 seq, const QString &query);

// CmdSetWindowLayout: hasGeometry (u8), x, y (i32), width, height (u32),
// maximized (u8), the sidebar and queue ratios (f32), visualizationMode (u8),
// followCurrentTrack (u8), and panesLocked (u8).
QByteArray encodeCommandWindowLayout(const WindowLayout &layout);
// CmdSetQueueColumnWidths: the artist, album and length widths (u16), 0 for
// the default, then the request's u32 generation.
QByteArray encodeCommandQueueColumnWidths(const QueueColumnWidths &widths, quint32 generation);
// CmdSetKeyboardShortcuts: a u32 count of actions, each its id and its
// sequences as strings, then the request's u32 generation. Empty, which is
// not sent, for an entry out of bounds or more than the backend keeps.
QByteArray encodeCommandKeyboardShortcuts(const KeyboardShortcuts &shortcuts, quint32 generation);
QByteArray encodeCommandStringList(quint16 cmdId, const QStringList &values);
// Queue commands for rows of the queue at `revision`.
QByteArray encodeCommandQueueRow(quint16 cmdId, quint64 revision, quint32 index);
QByteArray encodeCommandSelectQueue(quint64 revision, quint64 serial, qint32 index);
QByteArray encodeCommandMoveQueue(quint64 revision, quint32 from, quint32 to);
QByteArray encodeCommandRemoveMany(quint64 revision, const QList<quint32> &indices);
QByteArray encodeCommandTogglePlayNext(quint64 revision, const QList<quint32> &rows);
// CmdMoveQueueRows: the u64 revision, a u8 QueueRowsMove, the u32 row a
// move before goes before, and a u32 count of u32 rows.
QByteArray encodeCommandMoveQueueRows(
    quint64 revision, QueueRowsMove how, quint32 before, const QList<quint32> &rows);
// CmdQueueLibraryItems: a u8 QueuePlacement, the u64 revision and u32 row an
// insertion goes before, and a u32 count of rows, each a u8 kind and its
// value: the paths as a list of strings, the artist or root as a string, or
// an album's artist and album as two strings.
QByteArray encodeCommandQueueLibraryItems(
    QueuePlacement placement, quint64 revision, quint32 before, const LibraryQueueItems &items);

bool decodeSnapshotPacket(const QByteArray &packet, DecodedSnapshot *out, QString *errorMessage);
// A library tree frame: a u16 count of the expanded keys and the keys, the
// saved selection key, the saved top row's key, its f32 offset and the u32
// Show in Library generation, then the tree's rows to the end. Laid out by
// encode_library_tree_frame in src/frontend_bridge/ffi.rs.
bool decodeLibraryTreeFrame(const QByteArray &frame, DecodedLibraryTree *out, QString *errorMessage);
bool decodeSearchResultsFrame(
    const QByteArray &payload,
    DecodedSearchResults *out,
    QString *errorMessage);

} // namespace BinaryBridgeCodec

// Passed through QML from the library model to the bridge client.
Q_DECLARE_METATYPE(BinaryBridgeCodec::LibraryQueueItems)
