// SPDX-License-Identifier: GPL-3.0-or-later

#include "MprisController.h"
#include "TrackPath.h"

#include "BridgeClient.h"
#include "DiagnosticsLog.h"
#include "CoverImageProvider.h"
#include "WindowActivation.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QFileInfo>
#include <QGuiApplication>
#include <QUrl>
#include <QTimer>
#include <QVariant>

namespace {

constexpr auto kMprisService = "org.mpris.MediaPlayer2.ferrous";
constexpr auto kMprisObjectPath = "/org/mpris/MediaPlayer2";
constexpr auto kMprisRootInterface = "org.mpris.MediaPlayer2";
constexpr auto kMprisPlayerInterface = "org.mpris.MediaPlayer2.Player";
// The desktop entry when the app has none set: tests, and a build run from
// its build directory.
constexpr auto kDesktopEntryName = "ferrous";
constexpr auto kNoTrackPath = "/org/mpris/MediaPlayer2/TrackList/NoTrack";

bool fuzzyDifferent(double left, double right) {
    return std::abs(left - right) > 0.0005;
}

QString normalizedPlaybackState(const BridgeClient *bridge) {
    if (bridge == nullptr) {
        return QStringLiteral("Stopped");
    }
    const QString state = bridge->playbackState();
    if (state == QStringLiteral("Playing") || state == QStringLiteral("Paused")) {
        return state;
    }
    return QStringLiteral("Stopped");
}

} // namespace

class MprisRootAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(bool CanQuit READ canQuit)
    Q_PROPERTY(bool Fullscreen READ fullscreen)
    Q_PROPERTY(bool CanSetFullscreen READ canSetFullscreen)
    Q_PROPERTY(bool CanRaise READ canRaise)
    Q_PROPERTY(bool HasTrackList READ hasTrackList)
    Q_PROPERTY(QString Identity READ identity)
    Q_PROPERTY(QString DesktopEntry READ desktopEntry)
    Q_PROPERTY(QStringList SupportedUriSchemes READ supportedUriSchemes)
    Q_PROPERTY(QStringList SupportedMimeTypes READ supportedMimeTypes)

public:
    explicit MprisRootAdaptor(MprisController *controller)
        : QDBusAbstractAdaptor(controller)
        , m_controller(controller) {}

    bool canQuit() const { return m_controller->canQuit(); }
    bool fullscreen() const { return m_controller->fullscreen(); }
    bool canSetFullscreen() const { return m_controller->canSetFullscreen(); }
    bool canRaise() const { return m_controller->canRaise(); }
    bool hasTrackList() const { return m_controller->hasTrackList(); }
    QString identity() const { return m_controller->identity(); }
    QString desktopEntry() const { return m_controller->desktopEntry(); }
    QStringList supportedUriSchemes() const { return m_controller->supportedUriSchemes(); }
    QStringList supportedMimeTypes() const { return m_controller->supportedMimeTypes(); }

public slots:
    void Raise() { m_controller->raiseWindow(); }
    void Quit() { m_controller->quitApplication(); }

private:
    MprisController *m_controller;
};

class MprisPlayerAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ playbackStatus)
    Q_PROPERTY(QString LoopStatus READ loopStatus WRITE setLoopStatus)
    Q_PROPERTY(double Rate READ rate WRITE setRate)
    Q_PROPERTY(bool Shuffle READ shuffle WRITE setShuffle)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(double Volume READ volume WRITE setVolume)
    Q_PROPERTY(qlonglong Position READ positionUs)
    Q_PROPERTY(double MinimumRate READ minimumRate)
    Q_PROPERTY(double MaximumRate READ maximumRate)
    Q_PROPERTY(bool CanGoNext READ canGoNext)
    Q_PROPERTY(bool CanGoPrevious READ canGoPrevious)
    Q_PROPERTY(bool CanPlay READ canPlay)
    Q_PROPERTY(bool CanPause READ canPause)
    Q_PROPERTY(bool CanSeek READ canSeek)
    Q_PROPERTY(bool CanControl READ canControl)

public:
    explicit MprisPlayerAdaptor(MprisController *controller)
        : QDBusAbstractAdaptor(controller)
        , m_controller(controller) {}

    QString playbackStatus() const { return m_controller->playbackStatus(); }
    QString loopStatus() const { return m_controller->loopStatus(); }
    void setLoopStatus(const QString &value) { m_controller->setLoopStatus(value); }
    double rate() const { return m_controller->rate(); }
    void setRate(double value) { m_controller->setRate(value); }
    bool shuffle() const { return m_controller->shuffle(); }
    void setShuffle(bool value) { m_controller->setShuffle(value); }
    QVariantMap metadata() const { return m_controller->metadata(); }
    double volume() const { return m_controller->volume(); }
    void setVolume(double value) { m_controller->setVolume(value); }
    qlonglong positionUs() const { return m_controller->positionUs(); }
    double minimumRate() const { return m_controller->minimumRate(); }
    double maximumRate() const { return m_controller->maximumRate(); }
    bool canGoNext() const { return m_controller->canGoNext(); }
    bool canGoPrevious() const { return m_controller->canGoPrevious(); }
    bool canPlay() const { return m_controller->canPlay(); }
    bool canPause() const { return m_controller->canPause(); }
    bool canSeek() const { return m_controller->canSeek(); }
    bool canControl() const { return m_controller->canControl(); }

public slots:
    void Next() { m_controller->next(); }
    void Previous() { m_controller->previous(); }
    void Pause() { m_controller->pause(); }
    void PlayPause() { m_controller->playPause(); }
    void Stop() { m_controller->stop(); }
    void Play() { m_controller->play(); }
    void Seek(qlonglong offsetUs) { m_controller->seek(offsetUs); }
    void SetPosition(const QDBusObjectPath &trackId, qlonglong positionUs) {
        m_controller->setPosition(trackId.path(), positionUs);
    }
    void OpenUri(const QString &uri) { m_controller->openUri(uri); }

signals:
    void Seeked(qlonglong positionUs);

private:
    MprisController *m_controller;
};

MprisController::MprisController(BridgeClient *bridge, QObject *parent)
    : QObject(parent)
    , m_bridge(bridge)
    , m_artLinks(CoverRevisionLinks::defaultDirectory()) {
    new MprisRootAdaptor(this);
    new MprisPlayerAdaptor(this);
    connect(&m_artLinks, &CoverRevisionLinks::linkReady, this, [this]() {
        handleBridgeChange(true);
    });
    connect(&m_artLinks, &CoverRevisionLinks::linkFailed, this, [this](const QString &message) {
        if (m_bridge != nullptr) {
            m_bridge->logDiagnostic(
                QStringLiteral("mpris"),
                QStringLiteral("album art keeps its own path: %1").arg(message));
        }
    });
    rebuildMetadata();
    if (m_bridge != nullptr) {
        connect(m_bridge, &BridgeClient::playbackChanged, this, [this]() {
            handleBridgeChange(false);
        });
        connect(m_bridge, &BridgeClient::trackIdentityChanged, this, [this]() {
            handleBridgeChange(true);
        });
        connect(m_bridge, &BridgeClient::trackMetadataChanged, this, [this]() {
            handleBridgeChange(true);
        });
        connect(m_bridge, &BridgeClient::snapshotChanged, this, [this]() {
            setEnabled(m_bridge->systemMediaControlsEnabled());
            handleBridgeChange(false);
        });
        connect(m_bridge, &BridgeClient::connectedChanged, this, [this]() {
            handleBridgeChange(false);
        });
        connect(m_bridge, &BridgeClient::seekLanded, this, [this](double seconds) {
            if (m_serviceRegistered) {
                emitSeeked(static_cast<qlonglong>(std::llround(std::max(0.0, seconds) * 1000000.0)));
            }
        });
    }

    QTimer::singleShot(0, this, [this]() {
        setEnabled(m_bridge != nullptr ? m_bridge->systemMediaControlsEnabled() : true);
    });
}

MprisController::~MprisController() {
    // A controller that never registered does not connect to the bus.
    if (!m_serviceRegistered && !m_objectRegistered) {
        return;
    }
    QDBusConnection sessionBus = QDBusConnection::sessionBus();
    if (!sessionBus.isConnected()) {
        return;
    }
    if (m_serviceRegistered) {
        sessionBus.unregisterService(QString::fromUtf8(kMprisService));
    }
    if (m_objectRegistered) {
        sessionBus.unregisterObject(QString::fromUtf8(kMprisObjectPath), QDBusConnection::UnregisterTree);
    }
}

bool MprisController::enabled() const {
    return m_enabled;
}

void MprisController::setEnabled(bool enabled) {
    if (m_enabled == enabled && (enabled ? m_serviceRegistered : !m_serviceRegistered)) {
        return;
    }
    m_enabled = enabled;
    updateRegistration();
}

bool MprisController::canQuit() const {
    return true;
}

bool MprisController::fullscreen() const {
    return false;
}

bool MprisController::canSetFullscreen() const {
    return false;
}

bool MprisController::canRaise() const {
    return true;
}

bool MprisController::hasTrackList() const {
    return false;
}

QString MprisController::identity() const {
    return QStringLiteral("Ferrous");
}

QString MprisController::desktopEntry() const {
    // The entry the app runs as, which is the Flatpak's app ID there.
    const QString desktopFileName = QGuiApplication::desktopFileName();
    return desktopFileName.isEmpty() ? QString::fromUtf8(kDesktopEntryName) : desktopFileName;
}

QStringList MprisController::supportedUriSchemes() const {
    return {QStringLiteral("file")};
}

QStringList MprisController::supportedMimeTypes() const {
    return {};
}

QString MprisController::playbackStatus() const {
    return normalizedPlaybackState(m_bridge);
}

QString MprisController::loopStatus() const {
    if (m_bridge == nullptr) {
        return QStringLiteral("None");
    }
    switch (std::clamp(m_bridge->repeatMode(), 0, 2)) {
    case 1:
        return QStringLiteral("Track");
    case 2:
        return QStringLiteral("Playlist");
    default:
        return QStringLiteral("None");
    }
}

double MprisController::rate() const {
    return 1.0;
}

void MprisController::setRate(double value) {
    if (value == 0.0) {
        pause();
    }
}

double MprisController::minimumRate() const {
    return 1.0;
}

double MprisController::maximumRate() const {
    return 1.0;
}

QVariantMap MprisController::metadata() const {
    return m_metadata;
}

qlonglong MprisController::positionUs() const {
    if (m_bridge == nullptr) {
        return 0;
    }
    return static_cast<qlonglong>(std::llround(currentPositionSeconds() * 1000000.0));
}

double MprisController::currentPositionSeconds() const {
    // Clients read Position when they need it, so it is extrapolated to now
    // rather than to the last frame.
    const PlaybackClock *clock = m_bridge->playbackClock();
    return clock->positionAt(clock->nowNs());
}

double MprisController::volume() const {
    if (m_bridge == nullptr) {
        return 1.0;
    }
    return std::clamp(m_bridge->volume(), 0.0, 1.0);
}

bool MprisController::shuffle() const {
    return m_bridge != nullptr && m_bridge->shuffleEnabled();
}

bool MprisController::canGoNext() const {
    return m_bridge != nullptr && m_bridge->queueLength() > 0;
}

bool MprisController::canGoPrevious() const {
    return m_bridge != nullptr && m_bridge->queueLength() > 0;
}

bool MprisController::canPlay() const {
    return m_bridge != nullptr
        && (m_bridge->queueLength() > 0 || !m_bridge->currentTrackPath().trimmed().isEmpty());
}

bool MprisController::canPause() const {
    const QString state = normalizedPlaybackState(m_bridge);
    return state == QStringLiteral("Playing") || state == QStringLiteral("Paused");
}

bool MprisController::canSeek() const {
    // Play starts a stopped track from its beginning, so the bridge does not
    // seek a stopped track.
    return m_bridge != nullptr
        && !m_bridge->currentTrackPath().trimmed().isEmpty()
        && m_bridge->durationSeconds() > 0.0
        && normalizedPlaybackState(m_bridge) != QStringLiteral("Stopped");
}

bool MprisController::canControl() const {
    return m_bridge != nullptr;
}

void MprisController::logCommand(const QString &command) const {
    if (m_bridge != nullptr) {
        m_bridge->logInfo(QStringLiteral("mpris"), command + QLatin1Char('.'));
    }
}

void MprisController::raiseWindow() {
    logCommand(QStringLiteral("Raise"));
    activateMainWindow();
}

void MprisController::quitApplication() {
    logCommand(QStringLiteral("Quit"));
    // The main window's close handler saves the settings and the queue, and
    // shows the user a failure, before it stops the backend.
    if (closeMainWindow()) {
        return;
    }
    // Without a main window, nothing in the UI can report a failed save.
    if (m_bridge != nullptr) {
        m_bridge->shutdown();
    }
    if (QCoreApplication *app = QCoreApplication::instance()) {
        app->quit();
    }
}

void MprisController::next() {
    logCommand(QStringLiteral("Next"));
    if (m_bridge != nullptr) {
        m_bridge->next();
    }
}

void MprisController::previous() {
    logCommand(QStringLiteral("Previous"));
    if (m_bridge != nullptr) {
        m_bridge->previous();
    }
}

void MprisController::pause() {
    logCommand(QStringLiteral("Pause"));
    if (m_bridge != nullptr && normalizedPlaybackState(m_bridge) == QStringLiteral("Playing")) {
        m_bridge->pause();
    }
}

void MprisController::playPause() {
    logCommand(QStringLiteral("PlayPause"));
    if (m_bridge == nullptr) {
        return;
    }
    if (normalizedPlaybackState(m_bridge) == QStringLiteral("Playing")) {
        m_bridge->pause();
        return;
    }
    m_bridge->play();
}

void MprisController::stop() {
    logCommand(QStringLiteral("Stop"));
    if (m_bridge != nullptr) {
        m_bridge->stop();
    }
}

void MprisController::play() {
    logCommand(QStringLiteral("Play"));
    if (m_bridge != nullptr) {
        m_bridge->play();
    }
}

void MprisController::setLoopStatus(const QString &loopStatusValue) {
    logCommand(QStringLiteral("LoopStatus set to %1").arg(loopStatusValue.trimmed()));
    if (m_bridge == nullptr) {
        return;
    }
    const QString normalized = loopStatusValue.trimmed();
    if (normalized == QStringLiteral("Track")) {
        m_bridge->setRepeatMode(1);
        return;
    }
    if (normalized == QStringLiteral("Playlist")) {
        m_bridge->setRepeatMode(2);
        return;
    }
    m_bridge->setRepeatMode(0);
}

void MprisController::setShuffle(bool enabledValue) {
    logCommand(enabledValue ? QStringLiteral("Shuffle set on") : QStringLiteral("Shuffle set off"));
    if (m_bridge != nullptr) {
        m_bridge->setShuffleEnabled(enabledValue);
    }
}

void MprisController::setVolume(double value) {
    logCommand(QStringLiteral("Volume set to %1%").arg(std::lround(std::clamp(value, 0.0, 1.0) * 100.0)));
    if (m_bridge != nullptr) {
        m_bridge->setVolume(std::clamp(value, 0.0, 1.0));
    }
}

void MprisController::seek(qlonglong offsetUs) {
    logCommand(QStringLiteral("Seek by %1 s")
                   .arg(QString::number(static_cast<double>(offsetUs) / 1000000.0, 'f', 1)));
    if (m_bridge == nullptr || !canSeek()) {
        return;
    }
    const double nextSeconds = std::clamp(
        currentPositionSeconds() + (static_cast<double>(offsetUs) / 1000000.0),
        0.0,
        std::max(0.0, m_bridge->durationSeconds()));
    m_bridge->seek(nextSeconds);
}

QString MprisController::localPathForOpenUri(const QString &uri) {
    const QUrl url(uri.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || !url.isLocalFile()) {
        return {};
    }
    return TrackPath::fromLocalUrl(url);
}

bool MprisController::openUri(const QString &uri) {
    const QString localPath = localPathForOpenUri(uri);
    logCommand(localPath.isEmpty() ? QStringLiteral("OpenUri with a URI that is not a local file")
                                   : QStringLiteral("OpenUri %1").arg(DiagnosticsLog::quotedPath(localPath)));
    if (localPath.isEmpty()) {
        if (calledFromDBus()) {
            sendErrorReply(
                QDBusError::NotSupported,
                QStringLiteral("Ferrous opens only local file:// URIs"));
        }
        return false;
    }
    if (m_bridge == nullptr) {
        return false;
    }
    m_bridge->replaceWithPaths(QStringList{localPath});
    return true;
}

void MprisController::setPosition(const QString &trackIdPath, qlonglong positionUs) {
    logCommand(QStringLiteral("SetPosition to %1 s")
                   .arg(QString::number(static_cast<double>(positionUs) / 1000000.0, 'f', 1)));
    if (m_bridge == nullptr || !canSeek()) {
        return;
    }
    // A client names the track it read from Metadata, and a call naming
    // another is stale. While the playing track's text is not known yet,
    // the exported track is the one before, and Position already reports
    // the playing track's, so a client that read either ID means the
    // playing track.
    if (trackIdPath != currentTrackIdPath()
        && trackIdPath != trackIdPathFor(m_bridge->currentTrackPath().trimmed())) {
        return;
    }
    const double nextSeconds = std::clamp(
        static_cast<double>(positionUs) / 1000000.0,
        0.0,
        std::max(0.0, m_bridge->durationSeconds()));
    m_bridge->seek(nextSeconds);
}

bool MprisController::ensureObjectRegistered() {
    if (m_objectRegistered) {
        return true;
    }
    QDBusConnection sessionBus = QDBusConnection::sessionBus();
    if (!sessionBus.isConnected()) {
        return false;
    }
    m_objectRegistered = sessionBus.registerObject(
        QString::fromUtf8(kMprisObjectPath),
        this,
        QDBusConnection::ExportAdaptors);
    return m_objectRegistered;
}

void MprisController::updateRegistration() {
    QDBusConnection sessionBus = QDBusConnection::sessionBus();
    if (!m_enabled) {
        if (m_serviceRegistered && sessionBus.isConnected()) {
            sessionBus.unregisterService(QString::fromUtf8(kMprisService));
        }
        m_serviceRegistered = false;
        m_hasPublishedPlayerState = false;
        return;
    }

    if (!ensureObjectRegistered()) {
        return;
    }
    if (!m_serviceRegistered) {
        m_serviceRegistered = sessionBus.registerService(QString::fromUtf8(kMprisService));
        if (!m_serviceRegistered) {
            return;
        }
        m_hasPublishedPlayerState = false;
        publishRootProperties();
    }
    publishPlayerState();
}

void MprisController::publishRootProperties() {
    if (!m_serviceRegistered) {
        return;
    }
    QVariantMap changed;
    changed.insert(QStringLiteral("CanQuit"), canQuit());
    changed.insert(QStringLiteral("Fullscreen"), fullscreen());
    changed.insert(QStringLiteral("CanSetFullscreen"), canSetFullscreen());
    changed.insert(QStringLiteral("CanRaise"), canRaise());
    changed.insert(QStringLiteral("HasTrackList"), hasTrackList());
    changed.insert(QStringLiteral("Identity"), identity());
    changed.insert(QStringLiteral("DesktopEntry"), desktopEntry());
    changed.insert(QStringLiteral("SupportedUriSchemes"), supportedUriSchemes());
    changed.insert(QStringLiteral("SupportedMimeTypes"), supportedMimeTypes());
    emitPropertiesChanged(QString::fromUtf8(kMprisRootInterface), changed);
}

void MprisController::publishPlayerState() {
    if (!m_serviceRegistered) {
        return;
    }

    const PublishedPlayerState nextState = currentPlayerState();
    QVariantMap changed;
    if (!m_hasPublishedPlayerState || m_lastPlayerState.playbackStatus != nextState.playbackStatus) {
        changed.insert(QStringLiteral("PlaybackStatus"), nextState.playbackStatus);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.loopStatus != nextState.loopStatus) {
        changed.insert(QStringLiteral("LoopStatus"), nextState.loopStatus);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.metadata != nextState.metadata) {
        changed.insert(QStringLiteral("Metadata"), nextState.metadata);
    }
    if (!m_hasPublishedPlayerState || fuzzyDifferent(m_lastPlayerState.volume, nextState.volume)) {
        changed.insert(QStringLiteral("Volume"), nextState.volume);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.shuffle != nextState.shuffle) {
        changed.insert(QStringLiteral("Shuffle"), nextState.shuffle);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canGoNext != nextState.canGoNext) {
        changed.insert(QStringLiteral("CanGoNext"), nextState.canGoNext);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canGoPrevious != nextState.canGoPrevious) {
        changed.insert(QStringLiteral("CanGoPrevious"), nextState.canGoPrevious);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canPlay != nextState.canPlay) {
        changed.insert(QStringLiteral("CanPlay"), nextState.canPlay);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canPause != nextState.canPause) {
        changed.insert(QStringLiteral("CanPause"), nextState.canPause);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canSeek != nextState.canSeek) {
        changed.insert(QStringLiteral("CanSeek"), nextState.canSeek);
    }
    if (!m_hasPublishedPlayerState || m_lastPlayerState.canControl != nextState.canControl) {
        changed.insert(QStringLiteral("CanControl"), nextState.canControl);
    }
    if (!m_hasPublishedPlayerState) {
        changed.insert(QStringLiteral("Rate"), nextState.canControl ? rate() : 1.0);
        changed.insert(QStringLiteral("MinimumRate"), minimumRate());
        changed.insert(QStringLiteral("MaximumRate"), maximumRate());
    }
    if (!changed.isEmpty()) {
        emitPropertiesChanged(QString::fromUtf8(kMprisPlayerInterface), changed);
    }
    // Seeks are reported when they land; see the seekLanded connection.
    if (m_hasPublishedPlayerState && positionJumped(nextState)) {
        emitSeeked(nextState.positionUs);
    }
    m_lastPlayerState = nextState;
    m_hasPublishedPlayerState = true;
}

void MprisController::emitPropertiesChanged(
    const QString &interfaceName,
    const QVariantMap &changed) const {
    if (changed.isEmpty()) {
        return;
    }
    QDBusMessage message = QDBusMessage::createSignal(
        QString::fromUtf8(kMprisObjectPath),
        QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("PropertiesChanged"));
    message << interfaceName << changed << QStringList{};
    sendSignal(message);
}

void MprisController::emitSeeked(qlonglong positionUs) const {
    QDBusMessage message = QDBusMessage::createSignal(
        QString::fromUtf8(kMprisObjectPath),
        QString::fromUtf8(kMprisPlayerInterface),
        QStringLiteral("Seeked"));
    message << positionUs;
    sendSignal(message);
}

void MprisController::sendSignal(const QDBusMessage &message) const {
    if (m_signalSink) {
        m_signalSink(message);
        return;
    }
    QDBusConnection::sessionBus().send(message);
}

void MprisController::handleBridgeChange(bool trackChanged) {
    const bool exportsPlayingTrack = m_bridge != nullptr
        && m_exportedTrackPath == m_bridge->currentTrackPath().trimmed();
    if (trackChanged || exportedTrackPath() != m_exportedTrackPath
        || (exportsPlayingTrack && currentLengthUs() != m_metadataLengthUs)) {
        rebuildMetadata();
    }
    if (m_serviceRegistered) {
        publishPlayerState();
    }
}

qlonglong MprisController::currentLengthUs() const {
    if (m_bridge == nullptr || m_bridge->durationSeconds() <= 0.0) {
        return 0;
    }
    return static_cast<qlonglong>(std::llround(m_bridge->durationSeconds() * 1000000.0));
}

QString MprisController::exportedTrackPath() const {
    if (m_bridge == nullptr) {
        return {};
    }
    // With no track before, the text has none to keep, and the playing
    // track is exported with what is known of it.
    const QString textPath = m_bridge->currentTrackTextPath().trimmed();
    return textPath.isEmpty() ? m_bridge->currentTrackPath().trimmed() : textPath;
}

QString MprisController::trackIdPathFor(const QString &trackPath) {
    if (trackPath.isEmpty()) {
        return QString::fromUtf8(kNoTrackPath);
    }
    const QByteArray digest = QCryptographicHash::hash(trackPath.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QStringLiteral("/org/mpris/MediaPlayer2/Track/%1").arg(QString::fromLatin1(digest));
}

void MprisController::rebuildMetadata() {
    const QString exportedPath = exportedTrackPath();
    const QString playingPath = m_bridge != nullptr ? m_bridge->currentTrackPath().trimmed() : QString{};
    const bool exportsPlayingTrack = exportedPath == playingPath;
    if (!exportsPlayingTrack && exportedPath == m_exportedTrackPath) {
        // The track before's whole metadata stays, as its text does in the
        // bridge: the length, art and album artist the bridge has now are
        // the playing track's.
        return;
    }
    m_exportedTrackPath = exportedPath;
    m_trackIdPath = trackIdPathFor(exportedPath);
    if (exportsPlayingTrack) {
        m_metadataLengthUs = currentLengthUs();
        // The bridge keeps the track before's cover until the playing
        // track's is known, also after its text is: until then the
        // exported track has no art.
        const bool coverIsExportedTracks = m_bridge != nullptr
            && m_bridge->currentTrackCoverTrackPath().trimmed() == exportedPath;
        m_artUrl = coverIsExportedTracks ? currentArtUrl() : QString{};
    } else {
        // A track before that this controller did not export: of it, only
        // its text is known.
        m_metadataLengthUs = 0;
        m_artUrl.clear();
    }
    m_metadata = buildMetadata();
}

QString MprisController::currentArtUrl() {
    if (m_bridge == nullptr) {
        return {};
    }
    // currentTrackCoverPath() may return an internal image://covers/ URL
    // (from the async QML image provider). MPRIS consumers need file:// URLs.
    const QString cover = m_bridge->currentTrackCoverPath().trimmed();
    constexpr QLatin1StringView coversPrefix("image://covers/");
    if (!cover.startsWith(coversPrefix)) {
        return cover;
    }
    const QString id = cover.mid(coversPrefix.size());
    const QString localPath = CoverImageProvider::pathForId(id);
    // The stamp changes when the image is replaced at the same path. GNOME
    // Shell compares art by file, so a replaced cover needs a path of its
    // own: a link named by the stamp.
    const QString link = m_artLinks.linkFor(localPath, CoverImageProvider::stampForId(id));
    QString url;
    if (!link.isEmpty()) {
        url = QUrl::fromLocalFile(link).toString(QUrl::FullyEncoded);
    } else if (m_artLinks.pending() && localPath == m_artCoverPath) {
        // The image changed; keep its last link until the new one exists.
        url = m_artUrl;
    } else {
        url = QUrl::fromLocalFile(localPath).toString(QUrl::FullyEncoded);
    }
    m_artCoverPath = localPath;
    return url;
}

QString MprisController::currentTrackIdPath() const {
    return m_trackIdPath;
}

QVariantMap MprisController::buildMetadata() const {
    QVariantMap out;
    out.insert(
        QStringLiteral("mpris:trackid"),
        QVariant::fromValue(QDBusObjectPath(m_trackIdPath)));
    if (m_bridge == nullptr) {
        return out;
    }

    const QString &trackPath = m_exportedTrackPath;
    if (!trackPath.isEmpty()) {
        out.insert(
            QStringLiteral("xesam:url"),
            TrackPath::fileUrl(trackPath));
    }

    QString title = m_bridge->currentTrackTitle().trimmed();
    if (title.isEmpty() && !trackPath.isEmpty()) {
        const QFileInfo info(trackPath);
        title = info.fileName().trimmed();
        if (title.isEmpty()) {
            title = trackPath;
        }
    }
    if (!title.isEmpty()) {
        out.insert(QStringLiteral("xesam:title"), title);
    }
    const QString artist = m_bridge->currentTrackArtist().trimmed();
    if (!artist.isEmpty()) {
        out.insert(QStringLiteral("xesam:artist"), QStringList{artist});
    }
    const QString albumArtist = m_bridge->currentTrackAlbumArtist().trimmed();
    if (!albumArtist.isEmpty()) {
        out.insert(QStringLiteral("xesam:albumArtist"), QStringList{albumArtist});
    }
    const QString album = m_bridge->currentTrackAlbum().trimmed();
    if (!album.isEmpty()) {
        out.insert(QStringLiteral("xesam:album"), album);
    }
    const QString genre = m_bridge->currentTrackGenre().trimmed();
    if (!genre.isEmpty()) {
        out.insert(QStringLiteral("xesam:genre"), QStringList{genre});
    }
    const QVariant year = m_bridge->currentTrackYear();
    if (year.isValid() && !year.isNull()) {
        out.insert(QStringLiteral("xesam:contentCreated"), QString::number(year.toInt()));
    }
    if (!m_artUrl.isEmpty()) {
        out.insert(QStringLiteral("mpris:artUrl"), m_artUrl);
    }
    if (m_metadataLengthUs > 0) {
        out.insert(QStringLiteral("mpris:length"), m_metadataLengthUs);
    }
    return out;
}

MprisController::PublishedPlayerState MprisController::currentPlayerState() const {
    PublishedPlayerState state;
    state.playbackStatus = playbackStatus();
    state.loopStatus = loopStatus();
    state.metadata = metadata();
    state.exportedTrackPath = m_exportedTrackPath;
    state.trackToken = m_bridge != nullptr ? m_bridge->currentTrackToken() : 0;
    state.positionUs = positionUs();
    state.volume = volume();
    state.shuffle = shuffle();
    state.canGoNext = canGoNext();
    state.canGoPrevious = canGoPrevious();
    state.canPlay = canPlay();
    state.canPause = canPause();
    state.canSeek = canSeek();
    state.canControl = canControl();
    return state;
}

bool MprisController::positionJumped(const PublishedPlayerState &nextState) const {
    // A client takes a new track ID to start from its beginning, and the
    // same one to play on. The position starts over under the same ID when
    // the same file plays again, as with Repeat-One, or when the next track
    // starts while the track before is still exported. It does not start
    // from the beginning when the export moves on to a track that started
    // before its text was known.
    const bool playStarted = nextState.trackToken != m_lastPlayerState.trackToken;
    const bool exportMoved = nextState.exportedTrackPath != m_lastPlayerState.exportedTrackPath;
    return playStarted != exportMoved
        && !nextState.exportedTrackPath.isEmpty()
        && nextState.playbackStatus != QStringLiteral("Stopped");
}

#include "MprisController.moc"
