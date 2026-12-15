// SPDX-License-Identifier: GPL-3.0-or-later

#include "BridgeClient.h"
#include "TrackPath.h"

#include "CoverImageProvider.h"
#include "DiagnosticsLog.h"
#include "FerrousBridgeFfi.h"
#include "ItunesPreviewImageProvider.h"
#include "LastFmStatusText.h"
#include "SpectrogramItem.h"
#include "SpectrogramViewFollow.h"
#include "SpectrogramSeekTrace.h"
#include "SpectrogramTraceLogging.h"
#include "WindowPresence.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>

#include <KLocalizedString>
#include <QDateTime>
#include <QQmlEngine>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QNetworkReply>
#include <QPointer>
#include <QNetworkRequest>
#include <QProcess>
#include <QQuickWindow>
#include <QScreen>
#include <QSet>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUrl>
#include <QUrlQuery>
#include <QtEndian>

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
#define FERROUS_PROFILE_LOG_DIAGNOSTIC(category, message) \
    do {                                                  \
        if (m_profileUiEnabled) {                         \
            logProfileDiagnostic(category, message);      \
        }                                                 \
    } while (false)
#define FERROUS_SPECTROGRAM_LOGF(...)               \
    do {                                            \
        if (SpectrogramTraceLogging::detailedEnabled()) { \
            std::fprintf(__VA_ARGS__);              \
        }                                           \
    } while (false)
#else
#define FERROUS_PROFILE_LOG_DIAGNOSTIC(category, message) \
    do {                                                  \
    } while (false)
#define FERROUS_SPECTROGRAM_LOGF(...) \
    do {                              \
    } while (false)
#endif

namespace {
constexpr quint8 kAnalysisFrameMagic = 0xA1;
constexpr quint8 kAnalysisFlagWaveform = 0x01;
constexpr quint8 kAnalysisFlagReset = 0x02;
constexpr quint8 kAnalysisFlagSpectrogram = 0x04;
constexpr quint8 kAnalysisFlagWaveformComplete = 0x08;
// The file is cut off where the waveform's coverage ends.
constexpr quint8 kAnalysisFlagWaveformEndsEarly = 0x10;
// The bytes of an analysis frame before its peaks: ffi.rs's
// ANALYSIS_FRAME_HEADER, with the waveform state's track token last.
constexpr qsizetype kAnalysisFrameHeaderBytes = 29;
constexpr quint32 kMaxAnalysisFrameBytes = 8 * 1024 * 1024;
constexpr int kMaxDiagnosticsLines = 2000;
constexpr int kItunesArtworkSearchRequestLimit = 50;
constexpr int kItunesArtworkResultDisplayLimit = 40;
// A 600 px preview is some 100 KiB: a larger answer is no preview, and the
// store keeps at most one of each of the 40 suggestions.
constexpr qint64 kItunesArtworkPreviewMaxBytes = 1024 * 1024;
constexpr int kItunesArtworkPreviewTimeoutMs = 15000;
// The farthest the library view's top edge is saved from the top of the
// row at it, as MAX_LIBRARY_VIEW_ANCHOR_OFFSET bounds it in the bridge.
// The rows' height follows the font size, so this only rules out nonsense.
constexpr double kMaxLibraryViewAnchorOffset = 4096.0;

// The category's name in the diagnostics log, as ErrorCategory::log_name
// in src/frontend_bridge/errors.rs names it for the lines the backend logs.
QString errorCategoryLogName(BinaryBridgeCodec::ErrorCategory category) {
    switch (category) {
    case BinaryBridgeCodec::ErrorCategorySystem:
        return QStringLiteral("system");
    case BinaryBridgeCodec::ErrorCategoryPlayback:
        return QStringLiteral("playback");
    case BinaryBridgeCodec::ErrorCategoryLibrary:
        return QStringLiteral("library");
    case BinaryBridgeCodec::ErrorCategoryAnalysis:
        return QStringLiteral("analysis");
    case BinaryBridgeCodec::ErrorCategoryTags:
        return QStringLiteral("tags");
    case BinaryBridgeCodec::ErrorCategoryLastFm:
        return QStringLiteral("lastfm");
    case BinaryBridgeCodec::ErrorCategorySettings:
        return QStringLiteral("settings");
    }
    return QStringLiteral("system");
}

bool shouldEmitUiProfileLog(qint64 nowMs, qint64 *lastMs, qint64 minIntervalMs = 250) {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (lastMs == nullptr) {
        return true;
    }
    if (*lastMs != 0 && (nowMs - *lastMs) < minIntervalMs) {
        return false;
    }
    *lastMs = nowMs;
    return true;
#else
    (void)nowMs;
    (void)lastMs;
    (void)minIntervalMs;
    return false;
#endif
}

bool isNewerSeq(quint32 seq, quint32 last) {
    return static_cast<qint32>(seq - last) > 0;
}

QString normalizeLocalPathArg(const QString &path, quint64 *coverStamp = nullptr) {
    QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }

    if (trimmed.startsWith(QStringLiteral("QUrl(\"")) && trimmed.endsWith(QStringLiteral("\")"))) {
        trimmed = trimmed.mid(6, trimmed.size() - 8);
    }

    constexpr QLatin1StringView coversPrefix("image://covers/");
    if (trimmed.startsWith(coversPrefix)) {
        QString localPath = trimmed.mid(coversPrefix.size());
        if (coverStamp) {
            *coverStamp = CoverImageProvider::stampForId(localPath);
        }
        const int queryPos = localPath.indexOf(QLatin1Char('?'));
        const int fragmentPos = localPath.indexOf(QLatin1Char('#'));
        int endPos = localPath.size();
        if (queryPos >= 0) {
            endPos = std::min(endPos, queryPos);
        }
        if (fragmentPos >= 0) {
            endPos = std::min(endPos, fragmentPos);
        }
        localPath.truncate(endPos);
        localPath = QUrl::fromPercentEncoding(localPath.toUtf8()).trimmed();
        if (!localPath.isEmpty()) {
            return localPath;
        }
    }

    const QUrl asUrl(trimmed);
    if (asUrl.isValid() && asUrl.isLocalFile()) {
        const QString localPath = TrackPath::fromLocalUrl(asUrl).trimmed();
        if (!localPath.isEmpty()) {
            return localPath;
        }
    }

    if (trimmed.startsWith(QStringLiteral("file://"))) {
        const QString localPath = TrackPath::fromLocalUrl(QUrl(trimmed)).trimmed();
        if (!localPath.isEmpty()) {
            return localPath;
        }
    }

    return trimmed;
}

std::pair<QString, quint64> imageFileKey(const QString &source) {
    quint64 stamp = 0;
    const QString path = normalizeLocalPathArg(source, &stamp);
    return {path, stamp};
}

QString normalizeRootNameArg(const QString &name) {
    return name.trimmed();
}

QString rootSearchLabel(const QString &path, const QString &name) {
    const QString trimmedName = normalizeRootNameArg(name);
    if (!trimmedName.isEmpty()) {
        return trimmedName;
    }
    const QFileInfo info(path);
    const QString base = info.fileName().trimmed();
    return base.isEmpty() ? path : base;
}

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
QString playbackLogPathField(const QString &path) {
    const QString trimmed = path.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("<none>") : trimmed;
}
#endif

QString formatBinaryFileSize(qint64 sizeBytes) {
    if (sizeBytes < 0) {
        return {};
    }

    static constexpr const char *kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double scaled = static_cast<double>(sizeBytes);
    int unitIndex = 0;
    while (scaled >= 1024.0 && unitIndex < 4) {
        scaled /= 1024.0;
        ++unitIndex;
    }

    const QLocale locale = QLocale::system();
    if (unitIndex == 0) {
        return i18nc("@info file size in bytes", "%1 B", locale.toString(sizeBytes));
    }

    const int precision = scaled >= 10.0 ? 0 : 1;
    return i18nc("@info file size: size, unit such as MiB, size in bytes", "%1 %2 (%3 bytes)",
                 locale.toString(scaled, 'f', precision),
                 QString::fromLatin1(kUnits[unitIndex]),
                 locale.toString(sizeBytes));
}

QString canonicalizeSearchQuery(const QString &query) {
    // Keep UI and backend semantics aligned: backend splits on whitespace.
    // Canonicalization avoids duplicate sends from trailing/multiple spaces.
    return query.simplified();
}

// The URL that shows the backend's cover at path; stamp is the backend's
// cover stamp, which changes when the image is replaced at the same path.
QString searchCoverUrlFast(const QString &path, quint64 stamp) {
    if (path.isEmpty()) {
        return {};
    }
    if (path.startsWith(QStringLiteral("qrc:/")) || path.startsWith(QStringLiteral(":/"))) {
        return path;
    }
    if (path.startsWith(QStringLiteral("image://"))) {
        return path;
    }
    if (path.startsWith(QStringLiteral("file://"))) {
        return path;
    }
    // Route through the async image provider so file I/O never blocks
    // the main thread — critical for network-mounted libraries.
    return CoverImageProvider::urlForPath(path, stamp);
}

QString cacheOnlyLocalFileUrl(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (trimmed.startsWith(QStringLiteral("qrc:/")) || trimmed.startsWith(QStringLiteral(":/"))) {
        return trimmed;
    }
    if (trimmed.startsWith(QStringLiteral("file://"))) {
        return trimmed;
    }

    const QUrl url(trimmed);
    if (url.isValid() && !url.scheme().isEmpty() && !url.isLocalFile()) {
        return trimmed;
    }

    const QString localPath = normalizeLocalPathArg(trimmed);
    if (localPath.isEmpty()) {
        return {};
    }
    return QUrl::fromLocalFile(localPath).toString(QUrl::FullyEncoded);
}

QString normalizedItunesMatchKey(const QString &value) {
    return value.simplified().toCaseFolded();
}

// Apple's https thumbnail URL `artworkUrl100` without its user, query and
// fragment, or nothing when it is none: the URLs fetched from it go only to
// Apple's image CDN.
std::optional<QUrl> itunesThumbnailUrl(const QString &artworkUrl100) {
    QUrl url(artworkUrl100.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QStringLiteral("https")
        || !url.host().endsWith(QStringLiteral(".mzstatic.com"))) {
        return std::nullopt;
    }
    const QString path = url.path();
    const qsizetype lastSlash = path.lastIndexOf(QLatin1Char('/'));
    if (!path.left(std::max<qsizetype>(0, lastSlash)).contains(QStringLiteral("/image/thumb/"))) {
        return std::nullopt;
    }
    url.setUserInfo(QString());
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

QString imageFormatExtension(const QByteArray &format) {
    const QByteArray lower = format.trimmed().toLower();
    if (lower == "jpeg") {
        return QStringLiteral("jpg");
    }
    if (lower == "tiff") {
        return QStringLiteral("tif");
    }
    return QString::fromLatin1(lower);
}

int readEnvMillis(const char *key, int fallback) {
    bool ok = false;
    const int value = qEnvironmentVariableIntValue(key, &ok);
    if (!ok) {
        return fallback;
    }
    return std::clamp(value, 8, 1000);
}

// Whether `canonicalPath` is in the backend's cache of the art that tracks
// embed: `$XDG_CACHE_HOME/ferrous/embedded_covers` (src/paths.rs and
// src/metadata/cover_cache.rs), which Qt's generic cache location follows.
bool isEmbeddedCoverCachePath(const QString &canonicalPath) {
    const QString cacheRoot = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (cacheRoot.isEmpty()) {
        return false;
    }
    const QString cacheDir =
        QDir(cacheRoot + QStringLiteral("/ferrous/embedded_covers")).canonicalPath();
    return !cacheDir.isEmpty() && canonicalPath.startsWith(cacheDir + QLatin1Char('/'));
}

QVariantMap readImageFileDetails(const QString &path) {
    QVariantMap out;

    const QString localPath = normalizeLocalPathArg(path);
    if (localPath.isEmpty()) {
        return out;
    }

    const QFileInfo info(localPath);
    if (!info.exists() || !info.isFile()) {
        return out;
    }

    const QString resolvedPath = info.canonicalFilePath().isEmpty()
        ? info.absoluteFilePath()
        : info.canonicalFilePath();
    out.insert(QStringLiteral("path"), resolvedPath);
    out.insert(QStringLiteral("fileName"), info.fileName());
    out.insert(QStringLiteral("embeddedCover"), isEmbeddedCoverCachePath(resolvedPath));

    const qint64 sizeBytes = info.size();
    if (sizeBytes >= 0) {
        out.insert(QStringLiteral("fileSizeBytes"), sizeBytes);
        out.insert(QStringLiteral("fileSizeText"), formatBinaryFileSize(sizeBytes));
    }

    const QString suffix = info.suffix().trimmed().toUpper();
    if (!suffix.isEmpty()) {
        out.insert(QStringLiteral("extension"), suffix);
    }

    const QMimeDatabase mimeDb;
    const auto mimeType = mimeDb.mimeTypeForFile(info, QMimeDatabase::MatchDefault);
    const QString mimeName = mimeType.name().trimmed();
    if (!mimeName.isEmpty() && mimeName != QStringLiteral("application/octet-stream")) {
        out.insert(QStringLiteral("mimeType"), mimeName);
    }

    QString fileType = mimeType.comment().trimmed();
    QImageReader reader(resolvedPath);
    const QSize imageSize = reader.size();
    if (imageSize.isValid()) {
        out.insert(QStringLiteral("width"), imageSize.width());
        out.insert(QStringLiteral("height"), imageSize.height());
        out.insert(
            QStringLiteral("resolutionText"),
            QStringLiteral("%1 x %2").arg(imageSize.width()).arg(imageSize.height()));
    }

    const QString format = QString::fromLatin1(reader.format()).trimmed().toUpper();
    if (!format.isEmpty()) {
        out.insert(QStringLiteral("format"), format);
    }

    if (fileType.isEmpty()) {
        if (!format.isEmpty()) {
            fileType = i18nc("@info image file type, such as PNG image", "%1 image", format);
        } else if (!suffix.isEmpty()) {
            fileType = i18nc("@info image file type, such as PNG image", "%1 image", suffix);
        }
    }
    if (!fileType.isEmpty()) {
        out.insert(QStringLiteral("fileType"), fileType);
    }

    return out;
}

} // namespace

QString BridgeClient::itunesArtworkFoundText(int count) {
    // The count alone, a label of its own: the dialog says after it when
    // the full-size images download (one sentence held both).
    return i18ncp("@info:status", "%1 suggestion", "%1 suggestions", count);
}

QString BridgeClient::itunesSearchFailureText(QNetworkReply::NetworkError error, const QString &systemText) {
    // The proxy's failures in words that say what refused or failed, not
    // the transport's ("Proxy connection refused").
    switch (error) {
    case QNetworkReply::ProxyConnectionRefusedError:
        return i18nc("@info:status", "The proxy refused the connection.");
    case QNetworkReply::ProxyConnectionClosedError:
        return i18nc("@info:status", "The proxy closed the connection.");
    case QNetworkReply::ProxyNotFoundError:
        return i18nc("@info:status", "The proxy server couldn’t be found.");
    case QNetworkReply::ProxyTimeoutError:
        return i18nc("@info:status", "The proxy didn’t respond in time.");
    case QNetworkReply::ProxyAuthenticationRequiredError:
        return i18nc("@info:status", "The proxy asks for a user name and password.");
    default:
        return systemText;
    }
}

QString BridgeClient::itunesArtworkPendingDetailsText() {
    // In words, not "loads on preview or apply".
    return i18nc("@info:status", "Its size and format show once you preview or apply it.");
}

QString BridgeClient::itunesArtworkLoadingDetailsText() {
    return i18nc("@info:status", "Loading full-size image…");
}

QString BridgeClient::itunesArtworkUrl(const QString &artworkUrl100) {
    // Apple's image CDN no longer serves the original uploads
    // (a5.mzstatic.com/us/r1000/... answers 403) and rejects renditions over
    // 10000 px (100000x100000-999 answers 400). A 10000x10000-999 rendition
    // is the source image at its own size, not upscaled. The URL is fetched,
    // so only Apple's https thumbnail URLs are accepted.
    std::optional<QUrl> thumbnail = itunesThumbnailUrl(artworkUrl100);
    if (!thumbnail) {
        return {};
    }
    QUrl url = *thumbnail;
    const QString path = url.path();
    const QString sourcePath = path.left(path.lastIndexOf(QLatin1Char('/')));
    // PNG sources stay lossless; JPEG, TIFF and other sources come as JPEG.
    const QString sourceSegment = sourcePath.mid(sourcePath.lastIndexOf(QLatin1Char('/')) + 1);
    const bool pngSource =
        QFileInfo(sourceSegment).suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) == 0;
    url.setPath(sourcePath + QStringLiteral("/10000x10000-999.")
                + (pngSource ? QStringLiteral("png") : QStringLiteral("jpg")));
    return url.toString(QUrl::FullyEncoded);
}

QString BridgeClient::itunesArtworkPreviewUrl(const QString &artworkUrl100) {
    // The rendition the 100 px thumbnail names, 600 px instead: the same
    // URL check as the full-size image's, as it is fetched too.
    std::optional<QUrl> url = itunesThumbnailUrl(artworkUrl100);
    if (!url) {
        return {};
    }
    const QString path = url->path();
    const qsizetype nameStart = path.lastIndexOf(QLatin1Char('/')) + 1;
    QString name = path.mid(nameStart);
    name.replace(QStringLiteral("100x100bb"), QStringLiteral("600x600bb"));
    url->setPath(path.left(nameStart) + name);
    return url->toString(QUrl::FullyEncoded);
}

BridgeClient::ItunesArtworkAssetJobResult BridgeClient::processItunesArtworkAssetPayload(
    const QByteArray &payload,
    const QString &tempDirPath,
    quint64 generation,
    int candidateIndex)
{
    BridgeClient::ItunesArtworkAssetJobResult result;
    result.generation = generation;
    result.candidateIndex = candidateIndex;

    if (payload.isEmpty()) {
        result.errorMessage = i18nc("@info", "Failed to load the full-size image.");
        return result;
    }
    if (tempDirPath.trimmed().isEmpty()) {
        result.errorMessage = i18nc("@info", "Failed to prepare temporary artwork cache.");
        return result;
    }

    QBuffer buffer;
    buffer.setData(payload);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QByteArray format = reader.format().trimmed().toLower();
    const QString sourceExtension = imageFormatExtension(format);
    const auto sourceTransform = reader.transformation();
    if (sourceExtension != QStringLiteral("png")
        && sourceExtension != QStringLiteral("jpg")
        && sourceExtension != QStringLiteral("tif")) {
        result.errorMessage = i18nc("@info", "Unsupported artwork format returned by iTunes.");
        return result;
    }

    const QImage image = reader.read();
    if (image.isNull()) {
        result.errorMessage = i18nc("@info", "Failed to decode downloaded artwork.");
        return result;
    }

    const QString baseName = QStringLiteral("candidate-%1-%2")
        .arg(generation)
        .arg(candidateIndex, 3, 10, QChar('0'));
    const QString originalPath = QDir(tempDirPath).filePath(
        baseName + QStringLiteral("-orig.") + sourceExtension);
    QFile originalFile(originalPath);
    if (!originalFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || originalFile.write(payload) != payload.size()) {
        result.errorMessage = i18nc("@info", "Failed to cache downloaded artwork.");
        return result;
    }
    originalFile.close();

    const int side = std::min(image.width(), image.height());
    const int x = std::max(0, (image.width() - side) / 2);
    const int y = std::max(0, (image.height() - side) / 2);
    const bool needsCrop = image.width() != image.height();
    const QImage normalized = !needsCrop
        ? image
        : image.copy(x, y, side, side);
    const QString normalizedExtension = sourceExtension == QStringLiteral("png")
        ? QStringLiteral("png")
        : QStringLiteral("jpg");
    const bool needsTransformBake = sourceTransform != QImageIOHandler::TransformationNone;
    const bool canReuseOriginalAsset =
        !needsCrop
        && !needsTransformBake
        && sourceExtension == normalizedExtension;

    QString normalizedPath = originalPath;
    if (!canReuseOriginalAsset) {
        normalizedPath = QDir(tempDirPath).filePath(
            baseName + QStringLiteral("-normalized.") + normalizedExtension);
        const bool saved = normalizedExtension == QStringLiteral("jpg")
            ? normalized.save(normalizedPath, "JPG", 95)
            : normalized.save(normalizedPath, "PNG");
        if (!saved) {
            result.errorMessage = i18nc("@info", "Failed to normalize downloaded artwork.");
            return result;
        }
    }

    result.success = true;
    result.normalizedPath = normalizedPath;
    result.downloadPath = originalPath;
    result.imageDetails = readImageFileDetails(normalizedPath);
    return result;
}

namespace {

QString playbackStateText(int state, const QString &fallback) {
    switch (state) {
    case 0:
        return QStringLiteral("Stopped");
    case 1:
        return QStringLiteral("Playing");
    case 2:
        return QStringLiteral("Paused");
    default:
        return fallback;
    }
}

// Import and scan summaries can both carry this reason (src/mogg.rs).
constexpr QLatin1StringView unsupportedMogg("[unsupported-mogg]");

QString translatedFileProblem(QString message) {
    if (message == QLatin1StringView("[scrub-failed]")) {
        return i18nc("@info", "Couldn’t scrub this track.");
    }
    constexpr QLatin1StringView noAudio("[video-no-audio]");
    if (message.endsWith(noAudio)) {
        message.chop(noAudio.size());
        message += i18nc("@info", "Videos without audio tracks cannot be played.");
    } else if (message.endsWith(unsupportedMogg)) {
        message.chop(unsupportedMogg.size());
        message += i18nc("@info", "Ferrous can only play standalone, unencrypted Ogg Vorbis recordings in MOGG files.");
    }
    return message;
}

QString knownChannelLayout(const QStringList &labels) {
    if (labels.size() == 1 && (labels[0] == QStringLiteral("M")
        || labels[0] == QStringLiteral("L") || labels[0] == QStringLiteral("C"))) {
        return QStringLiteral("mono");
    }
    const QStringList positions{QStringLiteral("L"), QStringLiteral("R"), QStringLiteral("C"),
        QStringLiteral("LFE"), QStringLiteral("RL"), QStringLiteral("RR"),
        QStringLiteral("SL"), QStringLiteral("SR")};
    unsigned mask = 0;
    for (const auto &label : labels) {
        const auto index = positions.indexOf(label);
        if (index < 0 || (mask & (1U << index))) return {};
        mask |= 1U << index;
    }
    switch (mask) {
    case 0x03: return QStringLiteral("stereo");
    case 0x33: case 0xc3: return QStringLiteral("4.0");
    case 0x37: case 0xc7: return QStringLiteral("5.0");
    case 0x3f: case 0xcf: return QStringLiteral("5.1");
    case 0xff: return QStringLiteral("7.1");
    default: return {};
    }
}

// The layout as a code, such as "stereo" or "5.1"; empty when it has no name.
QString channelLayoutCode(int channels, const QStringList &labels) {
    if (!labels.isEmpty() && labels.size() == channels) {
        return knownChannelLayout(labels);
    }
    switch (channels) {
    case 1:
        return QStringLiteral("mono");
    case 2:
        return QStringLiteral("stereo");
    default:
        return {};
    }
}

// The layout as the status bar names it: "Stereo", "Mono", or a surround
// code such as "5.1".
QString channelLayoutText(int channels, const QStringList &labels) {
    const QString code = channelLayoutCode(channels, labels);
    if (code == QStringLiteral("mono")) {
        return i18nc("@info:status channel layout", "Mono");
    }
    if (code == QStringLiteral("stereo")) {
        return i18nc("@info:status channel layout", "Stereo");
    }
    if (!code.isEmpty()) {
        return code;
    }
    return channels > 0 ? i18nc("@info:status number of audio channels", "%1 ch", channels) : QString{};
}

// The icon follows the layout, not its text, which is translated.
QString channelLayoutIconKey(int channels, const QStringList &labels) {
    return channelLayoutCode(channels, labels);
}

QString formatLabelFromPath(const QString &path) {
    const QString ext = QFileInfo(path).suffix().trimmed().toLower();
    if (ext == QStringLiteral("m4a")
        || ext == QStringLiteral("m4b")
        || ext == QStringLiteral("m4p")
        || ext == QStringLiteral("m4r")) {
        return QStringLiteral("AAC");
    }
    if (ext == QStringLiteral("aif")
        || ext == QStringLiteral("aiff")
        || ext == QStringLiteral("aifc")
        || ext == QStringLiteral("afc")) {
        return QStringLiteral("AIFF");
    }
    if (ext == QStringLiteral("ogg") || ext == QStringLiteral("mogg")) {
        return QStringLiteral("Vorbis");
    }
    if (ext == QStringLiteral("wv")) {
        return QStringLiteral("WavPack");
    }
    return ext.isEmpty() ? QString{} : ext.toUpper();
}

} // namespace

BridgeClient::BridgeClient(QObject *parent)
    : BridgeClient(nullptr, parent) {}

BridgeClient::BridgeClient(std::shared_ptr<DiagnosticsLog::LineQueue> diagnosticsQueue,
                           QObject *parent)
    : QObject(parent),
      m_playbackClock(new PlaybackClock(this)),
      m_diagnosticsQueue(diagnosticsQueue ? std::move(diagnosticsQueue)
                                          : std::make_shared<DiagnosticsLog::LineQueue>()) {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    m_profileUiEnabled = qEnvironmentVariableIsSet("FERROUS_PROFILE_UI")
        || qEnvironmentVariableIsSet("FERROUS_PROFILE");
#endif
    m_fileBrowserName = detectFileBrowserNameHeuristic();
    // The row count follows each row signal before anything else hears it,
    // so handlers of these signals read the count the rows have.
    const auto followQueueRows = [this]() {
        m_queueLength = m_queueRowsModel.rowCount();
        m_queuePathFirstIndexStale = true;
    };
    connect(&m_queueRowsModel, &QAbstractItemModel::rowsInserted, this, followQueueRows);
    connect(&m_queueRowsModel, &QAbstractItemModel::rowsRemoved, this, followQueueRows);
    connect(&m_queueRowsModel, &QAbstractItemModel::rowsMoved, this, followQueueRows);
    connect(&m_queueRowsModel, &QAbstractItemModel::modelReset, this, followQueueRows);
    connect(&m_queueRowsModel, &QAbstractItemModel::dataChanged, this, followQueueRows);
    m_diagnosticsWriter = std::make_unique<DiagnosticsLog::Writer>();
    m_diagnosticsLogPath = resolveDiagnosticsLogPath();
    // Lines queued on other threads are taken here, where they join this
    // object's. The destructor closes the queue, so no wake comes after.
    // The log's writer and path are set here, and the destructor closes the
    // queue before they go, so the sink, which runs on the thread that
    // queued, reads them safely; nor does a wake come after.
    m_diagnosticsQueue->setConsumer(
        [this]() {
            QMetaObject::invokeMethod(this, &BridgeClient::takeQueuedDiagnosticLines,
                                      Qt::QueuedConnection);
        },
        [this](const QStringList &lines) {
            if (!m_diagnosticsLogPath.isEmpty()) {
                // The disk is the writer's: no thread that logs waits for it.
                m_diagnosticsWriter->post(m_diagnosticsLogPath, lines);
            }
        });
    m_diagnosticsFlushTimer.setSingleShot(true);
    m_diagnosticsFlushTimer.setInterval(readEnvMillis("FERROUS_DIAGNOSTICS_FLUSH_MS", 25));
    connect(
        &m_diagnosticsFlushTimer,
        &QTimer::timeout,
        this,
        &BridgeClient::flushDiagnostics);
    reloadDiagnosticsFromDisk();
    logDiagnostic(QStringLiteral("ui"), QStringLiteral("BridgeClient started"));

    // The engine asks for a preview on its own threads; the store posts the
    // request here, and the destructor unsets it before this object goes.
    m_itunesArtworkPreviews = std::make_shared<ItunesPreviewStore>();
    m_itunesArtworkPreviews->setFetch([this](quint64 generation, int index) {
        QMetaObject::invokeMethod(
            this, [this, generation, index]() { fetchItunesArtworkPreview(generation, index); },
            Qt::QueuedConnection);
    });

    m_snapshotNotifyTimer.setSingleShot(true);
    m_snapshotNotifyTimer.setInterval(readEnvMillis("FERROUS_UI_SNAPSHOT_NOTIFY_MS", 33));
    connect(&m_snapshotNotifyTimer, &QTimer::timeout, this, [this]() {
        if (m_libraryChangedPending) {
            m_libraryChangedPending = false;
            emit libraryChanged();
        }
        if (m_libraryScanChangedPending) {
            m_libraryScanChangedPending = false;
            emit libraryScanChanged();
        }
        if (m_lastFmScrobbleChangedPending) {
            m_lastFmScrobbleChangedPending = false;
            emit lastFmScrobbleChanged();
        }
        if (m_snapshotChangedPending) {
            m_snapshotChangedPending = false;
            notifySpectrogramViewMode();
            notifySpectrogramDisplayMode();
            emit snapshotChanged();
        }
    });

    m_globalSearchDebounceTimer.setSingleShot(true);
    m_globalSearchDebounceMs = readEnvMillis("FERROUS_UI_SEARCH_DEBOUNCE_MS", 40);
    m_globalSearchShortDebounceMs = readEnvMillis(
        "FERROUS_UI_SEARCH_DEBOUNCE_SHORT_MS",
        std::max(100, m_globalSearchDebounceMs + 60));
    {
        bool ok = false;
        const int value =
            qEnvironmentVariableIntValue("FERROUS_UI_SEARCH_DEBOUNCE_SHORT_CHARS", &ok);
        m_globalSearchShortDebounceChars = ok ? std::clamp(value, 1, 8) : 1;
    }
    {
        const QByteArray raw = qgetenv("FERROUS_UI_SEARCH_LEGACY_LISTS");
        const QByteArray normalized = raw.trimmed().toLower();
        m_publishLegacySearchLists = !normalized.isEmpty()
            && normalized != QByteArrayLiteral("0")
            && normalized != QByteArrayLiteral("false")
            && normalized != QByteArrayLiteral("no");
    }
    m_globalSearchDebounceTimer.setInterval(m_globalSearchDebounceMs);
    connect(&m_globalSearchDebounceTimer, &QTimer::timeout, this, &BridgeClient::flushGlobalSearchQuery);
    m_queueSearchDebounceTimer.setSingleShot(true);
    connect(&m_queueSearchDebounceTimer, &QTimer::timeout, this, &BridgeClient::flushQueueSearchQuery);
    m_queueSearchRefreshTimer.setSingleShot(true);
    m_queueSearchRefreshTimer.setInterval(0);
    connect(&m_queueSearchRefreshTimer, &QTimer::timeout, this, &BridgeClient::flushQueueSearchQuery);
    // A whole new queue leaves no results: until its own arrive, the search
    // is in progress, not one that found nothing.
    connect(&m_queueRowsModel, &QAbstractItemModel::modelReset, this, [this]() {
        if (!m_queueSearchQuery.isEmpty()) {
            setQueueSearchResultsQuery(QString());
            setQueueSearchBusy(true);
        }
    });

    m_searchApplyDispatchMs = readEnvMillis("FERROUS_UI_SEARCH_APPLY_DISPATCH_MS", 12);
    m_searchApplyDispatchTimer.setSingleShot(true);
    m_searchApplyDispatchTimer.setInterval(m_searchApplyDispatchMs);
    connect(
        &m_searchApplyDispatchTimer,
        &QTimer::timeout,
        this,
        &BridgeClient::dispatchPendingSearchApplyFrame);

    m_searchModelApplyTimer.setSingleShot(true);
    m_searchModelApplyTimer.setInterval(0);
    connect(
        &m_searchModelApplyTimer,
        &QTimer::timeout,
        this,
        &BridgeClient::applyDeferredSearchDisplayRows);

    {
        bool ok = false;
        const int configuredBudgetMs =
            qEnvironmentVariableIntValue("FERROUS_UI_BRIDGE_POLL_BUDGET_MS", &ok);
        m_bridgePollBudgetMs = ok ? std::clamp(configuredBudgetMs, 1, 100) : 5;
    }
    m_bridgePollTimer.setSingleShot(true);
    m_bridgePollTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_bridgePollTimer, &QTimer::timeout, this, &BridgeClient::pollInProcessBridge);

    if (m_profileUiEnabled) {
        const int uiStallWatchdogIntervalMs =
            std::max(4, readEnvMillis("FERROUS_UI_STALL_WATCHDOG_MS", 8));
        const int uiStallThresholdMs =
            std::max(12, readEnvMillis("FERROUS_UI_STALL_THRESHOLD_MS", 20));
        m_uiStallWatchdogTimer.setTimerType(Qt::PreciseTimer);
        m_uiStallWatchdogTimer.setInterval(uiStallWatchdogIntervalMs);
        m_uiStallWatchdogElapsed.start();
        m_uiStallWatchdogLastTickMs = m_uiStallWatchdogElapsed.elapsed();
        connect(&m_uiStallWatchdogTimer, &QTimer::timeout, this, [this, uiStallThresholdMs, uiStallWatchdogIntervalMs]() {
            if (!m_uiStallWatchdogElapsed.isValid()) {
                m_uiStallWatchdogElapsed.start();
                m_uiStallWatchdogLastTickMs = m_uiStallWatchdogElapsed.elapsed();
                return;
            }

            const qint64 elapsedMs = m_uiStallWatchdogElapsed.elapsed();
            const qint64 gapMs = elapsedMs - m_uiStallWatchdogLastTickMs;
            m_uiStallWatchdogLastTickMs = elapsedMs;

            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (gapMs >= uiStallThresholdMs
                && shouldEmitUiProfileLog(nowMs, &m_lastUiStallProfileLogMs, 25)) {
                FERROUS_PROFILE_LOG_DIAGNOSTIC(
                    QStringLiteral("ui-prof"),
                    QStringLiteral(
                        "event_loop_stall ms=%1 timer_ms=%2 connected=%3 snapshot_pending=%4")
                        .arg(gapMs)
                        .arg(uiStallWatchdogIntervalMs)
                        .arg(m_connected ? 1 : 0)
                        .arg(m_snapshotChangedPending ? 1 : 0));
            }
        });
        m_uiStallWatchdogTimer.start();
    }

    startSearchApplyWorker();
    m_snapshotWorker = std::make_unique<QueueSnapshotWorker>([this]() {
        QMetaObject::invokeMethod(this, &BridgeClient::applyWorkerSnapshots, Qt::QueuedConnection);
    });
    m_queueRowsModel.setRowReleaser([worker = m_snapshotWorker.get()](QVector<QueueRowData> &&rows) {
        worker->release(std::move(rows));
    });
    startFileBrowserNameDetection();
    startInProcessBridge();
    scheduleSpectrogramActivityUpdate();
}

BridgeClient::~BridgeClient() {
    // Before anything it posts to goes. Later rows are freed here.
    m_snapshotWorker->stop();
    m_bridgePollTimer.stop();
    if (m_bridgeWakeNotifier != nullptr) {
        m_bridgeWakeNotifier->setEnabled(false);
        delete m_bridgeWakeNotifier;
        m_bridgeWakeNotifier = nullptr;
    }
    m_bridgeWakeFd = -1;
    m_uiStallWatchdogTimer.stop();
    m_globalSearchDebounceTimer.stop();
    m_searchApplyDispatchTimer.stop();
    m_itunesArtworkPreviews->setFetch({});
    cancelItunesArtworkRequests();
    // The engine's waiters for previews get none, if it is still there.
    m_itunesArtworkPreviews->reset(++m_itunesArtworkGeneration);
    resetItunesArtworkTempDir();
    shutdownBridgeGracefully();
    stopSearchApplyWorker();
    if (m_ffiBridge != nullptr) {
        // The app's window is gone by now, so waiting for the backend's
        // final saves holds up only the exit. The window closed only after
        // saveStateBeforeQuit saved the settings and the queue, or after the
        // user chose to quit without them.
        if (!ferrous_ffi_bridge_destroy(m_ffiBridge)) {
            logDiagnostic(
                QStringLiteral("bridge"),
                QStringLiteral("the backend did not stop cleanly before exiting; recent "
                               "settings, the queue, a playlist or Last.fm scrobbles may be missing, or "
                               "playback left a file open that it could not close"));
        } else {
            logInfo(QStringLiteral("app"), QStringLiteral("Ferrous quit cleanly."));
        }
        m_ffiBridge = nullptr;
    }
    m_diagnosticsFlushTimer.stop();
    // The lines still to write, then those the console writes later, which
    // wait until these are in the file and then go straight to it.
    m_diagnosticsQueue->close([this](const QStringList &lines) {
        if (!m_diagnosticsLogPath.isEmpty() && !lines.isEmpty()) {
            m_diagnosticsWriter->post(m_diagnosticsLogPath, lines);
        }
        m_diagnosticsWriter->waitUntilWritten();
    });
}

BridgeClient::FileBrowserNameDetector BridgeClient::s_fileBrowserNameDetector =
    &BridgeClient::detectFileBrowserName;

BridgeClient::BridgeCreator BridgeClient::s_bridgeCreator = &BridgeClient::createFfiBridge;

FerrousFfiBridge *BridgeClient::createFfiBridge(QString *reason) {
    // Room for the reasons the backend gives, which are a line long.
    std::array<std::uint8_t, 1024> buffer{};
    std::size_t length = 0;
    FerrousFfiBridge *bridge = ferrous_ffi_bridge_create(buffer.data(), buffer.size(), &length);
    if (bridge == nullptr && reason != nullptr) {
        *reason = QString::fromUtf8(reinterpret_cast<const char *>(buffer.data()),
                                    static_cast<qsizetype>(std::min(length, buffer.size())));
    }
    return bridge;
}

void BridgeClient::setFileBrowserNameDetector(FileBrowserNameDetector detector) {
    s_fileBrowserNameDetector = detector;
}

void BridgeClient::startFileBrowserNameDetection() {
    const FileBrowserNameDetector detector = s_fileBrowserNameDetector;
    if (detector == nullptr) {
        return;
    }
    const QPointer<BridgeClient> self(this);
    std::thread([self, detector]() {
        const QString detected = detector();
        QCoreApplication *app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [self, detected]() {
                if (!self) {
                    return;
                }
                self->applyDetectedFileBrowserName(detected);
            },
            Qt::QueuedConnection);
    }).detach();
}

void BridgeClient::applyDetectedFileBrowserName(const QString &name) {
    const QString trimmed = name.trimmed();
    // The name is whatever xdg-mime printed, made from a desktop file's
    // name, and goes into a menu item, whose label has to allow markup for
    // its mnemonic's underline: one with a <, which could start a tag, is
    // not used.
    if (trimmed.isEmpty() || trimmed.contains(QLatin1Char('<')) || m_fileBrowserName == trimmed) {
        return;
    }
    m_fileBrowserName = trimmed;
    scheduleSnapshotChanged();
}

bool BridgeClient::startInProcessBridge() {
    if (m_bridgeWakeNotifier != nullptr) {
        m_bridgeWakeNotifier->setEnabled(false);
        delete m_bridgeWakeNotifier;
        m_bridgeWakeNotifier = nullptr;
    }
    m_bridgeWakeFd = -1;

    QString reason;
    m_ffiBridge = s_bridgeCreator(&reason);
    if (m_ffiBridge == nullptr) {
        // As when the backend stops on its own: the user can't play anything.
        reason = reason.trimmed();
        setBackendFailure(reason.isEmpty()
                ? i18nc("@info", "The playback engine couldn’t start. "
                                 "Restart Ferrous to try again.")
                : i18nc("@info %1 is why, in English", "The playback engine couldn’t start: %1. "
                                                       "Restart Ferrous to try again.",
                        reason));
        return false;
    }

    m_bridgeWakeFd = ferrous_ffi_bridge_wakeup_fd(m_ffiBridge);
    if (m_bridgeWakeFd >= 0) {
        m_bridgeWakeNotifier = new QSocketNotifier(
            QSocketDescriptor(m_bridgeWakeFd),
            QSocketNotifier::Read,
            this);
        connect(
            m_bridgeWakeNotifier,
            &QSocketNotifier::activated,
            this,
            [this](QSocketDescriptor, QSocketNotifier::Type) {
                if (m_ffiBridge == nullptr || m_bridgeWakeNotifier == nullptr) {
                    return;
                }
                m_bridgeWakeNotifier->setEnabled(false);
                pollInProcessBridge();
            });
        m_bridgeWakeNotifier->setEnabled(true);
    } else {
        logDiagnostic(
            QStringLiteral("bridge"),
            QStringLiteral("wake fd unavailable; using continuation timer only"));
        scheduleBridgePoll(0);
    }
    if (!m_connected) {
        m_connected = true;
        emit connectedChanged();
    }
    logDiagnostic(QStringLiteral("bridge"), QStringLiteral("in-process bridge created"));
    requestSnapshot();
    return true;
}

void BridgeClient::startSearchApplyWorker() {
    std::lock_guard<std::mutex> lock(m_searchApplyMutex);
    if (m_searchApplyThread.joinable()) {
        return;
    }
    m_searchApplyStop = false;
    m_searchApplyThread = std::thread([this]() {
        searchApplyWorkerLoop();
    });
}

void BridgeClient::stopSearchApplyWorker() {
    {
        std::lock_guard<std::mutex> lock(m_searchApplyMutex);
        m_searchApplyStop = true;
        m_searchPendingInputFrame.reset();
    }
    {
        std::lock_guard<std::mutex> lock(m_searchOutputMutex);
        m_searchPendingOutputFrame.reset();
        m_searchOutputCoalescedDrops = 0;
    }
    m_searchApplyCv.notify_all();
    if (m_searchApplyThread.joinable()) {
        m_searchApplyThread.join();
    }
}

int BridgeClient::queuePathFirstIndex(const QString &path) const {
    if (path.isEmpty()) {
        return -1;
    }
    if (m_queuePathFirstIndexStale) {
        m_queuePathFirstIndex.clear();
        const int rows = m_queueRowsModel.rowCount();
        m_queuePathFirstIndex.reserve(rows);
        for (int index = 0; index < rows; ++index) {
            const QString &rowPath = m_queueRowsModel.rowAt(index)->path;
            if (!rowPath.isEmpty() && !m_queuePathFirstIndex.contains(rowPath)) {
                m_queuePathFirstIndex.insert(rowPath, index);
            }
        }
        m_queuePathFirstIndexStale = false;
    }
    return m_queuePathFirstIndex.value(path, -1);
}

void BridgeClient::cancelItunesArtworkRequests() {
    const auto replies = m_itunesArtworkReplies.values();
    m_itunesArtworkReplies.clear();
    m_itunesArtworkPreviewsFetched.clear();
    for (QNetworkReply *reply : replies) {
        if (!reply) {
            continue;
        }
        reply->abort();
        reply->deleteLater();
    }
}

std::shared_ptr<ItunesPreviewStore> BridgeClient::itunesArtworkPreviews() const {
    return m_itunesArtworkPreviews;
}

void BridgeClient::fetchItunesArtworkPreview(quint64 generation, int index) {
    if (generation != m_itunesArtworkGeneration || m_itunesArtworkPreviewsFetched.contains(index)) {
        return;
    }
    const QString url = index >= 0 && index < m_itunesArtworkCandidates.size()
        ? m_itunesArtworkCandidates[index].previewUrl : QString();
    if (url.isEmpty()) {
        m_itunesArtworkPreviews->deliver(generation, index, {});
        return;
    }
    m_itunesArtworkPreviewsFetched.insert(index);
    QNetworkRequest request{QUrl(url)};
    request.setTransferTimeout(kItunesArtworkPreviewTimeoutMs);
    // Checked as Apple's thumbnail URL: a redirect stays on its host.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    auto *reply = m_itunesArtworkNetwork->get(request);
    m_itunesArtworkReplies.insert(reply);
    // Qt reads no more than one byte past the cap, however fast the bytes
    // come, and the reply is dropped once they pass it, also without a
    // length.
    reply->setReadBufferSize(kItunesArtworkPreviewMaxBytes + 1);
    const auto abortWhenTooLarge = [reply](qint64 received, qint64 total) {
        if (received > kItunesArtworkPreviewMaxBytes || total > kItunesArtworkPreviewMaxBytes) {
            reply->abort();
        }
    };
    connect(reply, &QNetworkReply::downloadProgress, this, abortWhenTooLarge);
    connect(reply, &QNetworkReply::readyRead, this,
            [reply, abortWhenTooLarge]() { abortWhenTooLarge(reply->bytesAvailable(), -1); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, index]() {
        reply->deleteLater();
        // Not when it was cancelled with its search.
        if (!m_itunesArtworkReplies.remove(reply) || generation != m_itunesArtworkGeneration) {
            return;
        }
        QByteArray bytes;
        if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= kItunesArtworkPreviewMaxBytes) {
            bytes = reply->readAll();
        }
        if (bytes.isEmpty()) {
            // The row shows no preview, and the engine asks again for one
            // that it shows anew.
            m_itunesArtworkPreviewsFetched.remove(index);
            logDebug(QStringLiteral("itunes"),
                     QStringLiteral("The preview of suggestion %1 couldn't be loaded: %2")
                         .arg(index)
                         .arg(reply->error() == QNetworkReply::NoError ? QStringLiteral("too large or empty")
                                                                       : reply->errorString()));
        }
        m_itunesArtworkPreviews->deliver(generation, index, bytes);
    });
}

void BridgeClient::startItunesArtworkAssetDownload(int candidateIndex) {
    if (candidateIndex < 0 || candidateIndex >= m_itunesArtworkCandidates.size()) {
        return;
    }
    const QString trimmedUrl = m_itunesArtworkCandidates[candidateIndex].assetUrl.trimmed();
    QVariantMap row = itunesArtworkResultAt(candidateIndex);
    if (row.isEmpty()) {
        return;
    }
    if (trimmedUrl.isEmpty()) {
        row.insert(QStringLiteral("assetLoading"), false);
        row.insert(QStringLiteral("assetReady"), false);
        row.insert(
            QStringLiteral("assetError"),
            i18nc("@info", "No full-size image is available."));
        row.insert(
            QStringLiteral("detailStatusText"),
            i18nc("@info", "The full-size image couldn’t be loaded."));
        updateItunesArtworkResult(candidateIndex, row);
        return;
    }
    if (!ensureItunesArtworkTempDir()) {
        row.insert(QStringLiteral("assetLoading"), false);
        row.insert(QStringLiteral("assetReady"), false);
        row.insert(
            QStringLiteral("assetError"),
            i18nc("@info", "Failed to prepare temporary artwork cache."));
        row.insert(
            QStringLiteral("detailStatusText"),
            i18nc("@info", "The full-size image couldn’t be loaded."));
        updateItunesArtworkResult(candidateIndex, row);
        return;
    }

    const quint64 generation = m_itunesArtworkGeneration;
    const QString tempDirPath = m_itunesArtworkTempDir ? m_itunesArtworkTempDir->path() : QString();
    QNetworkRequest request{QUrl(trimmedUrl)};
    request.setTransferTimeout(30000);
    auto *reply = m_itunesArtworkNetwork->get(request);
    m_itunesArtworkReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, candidateIndex, tempDirPath]() {
        m_itunesArtworkReplies.remove(reply);
        const bool stale = generation != m_itunesArtworkGeneration;
        const auto error = reply->error();
        const QString errorText = reply->errorString();
        const QByteArray payload = reply->readAll();
        reply->deleteLater();
        if (stale) {
            return;
        }

        QVariantMap row = itunesArtworkResultAt(candidateIndex);
        if (row.isEmpty()) {
            return;
        }

        auto failCandidate = [this, candidateIndex, row](const QString &message) mutable {
            row.insert(QStringLiteral("assetLoading"), false);
            row.insert(QStringLiteral("assetReady"), false);
            row.insert(QStringLiteral("assetError"), message);
            row.insert(
                QStringLiteral("detailStatusText"),
                i18nc("@info", "The full-size image couldn’t be loaded."));
            updateItunesArtworkResult(candidateIndex, row);
        };

        if (error != QNetworkReply::NoError || payload.isEmpty()) {
            failCandidate(
                errorText.trimmed().isEmpty()
                    ? i18nc("@info", "Failed to load the full-size image.")
                    : i18nc("@info", "Failed to load the full-size image: %1", errorText));
            return;
        }

        const QPointer<BridgeClient> self(this);
        std::thread([self, payload, tempDirPath, generation, candidateIndex]() {
            BridgeClient::ItunesArtworkAssetJobResult result = BridgeClient::processItunesArtworkAssetPayload(
                payload,
                tempDirPath,
                generation,
                candidateIndex);
            QCoreApplication *app = QCoreApplication::instance();
            if (app == nullptr) {
                return;
            }
            QMetaObject::invokeMethod(
                app,
                [self, result = std::move(result)]() mutable {
                    if (!self) {
                        return;
                    }
                    self->applyItunesArtworkAssetJobResult(std::move(result));
                },
                Qt::QueuedConnection);
        }).detach();
    });
}

void BridgeClient::applyItunesArtworkAssetJobResult(ItunesArtworkAssetJobResult result) {
    if (result.generation != m_itunesArtworkGeneration) {
        return;
    }
    QVariantMap row = itunesArtworkResultAt(result.candidateIndex);
    if (row.isEmpty()) {
        return;
    }

    if (!result.success) {
        row.insert(QStringLiteral("assetLoading"), false);
        row.insert(QStringLiteral("assetReady"), false);
        row.insert(QStringLiteral("assetError"), result.errorMessage);
        row.insert(
            QStringLiteral("detailStatusText"),
            i18nc("@info", "The full-size image couldn’t be loaded."));
        updateItunesArtworkResult(result.candidateIndex, row);
        return;
    }

    cacheImageFileDetails({result.normalizedPath, 0}, {++m_imageFileDetailsGeneration, result.imageDetails});
    row.insert(QStringLiteral("previewSource"), cacheOnlyLocalFileUrl(result.normalizedPath));
    row.insert(QStringLiteral("normalizedPath"), result.normalizedPath);
    row.insert(QStringLiteral("normalizedUrl"), cacheOnlyLocalFileUrl(result.normalizedPath));
    row.insert(QStringLiteral("downloadPath"), result.downloadPath);
    row.insert(QStringLiteral("assetReady"), true);
    row.insert(QStringLiteral("assetLoading"), false);
    row.insert(QStringLiteral("assetError"), QString());
    row.insert(QStringLiteral("detailStatusText"), QString());
    for (auto it = result.imageDetails.constBegin(); it != result.imageDetails.constEnd(); ++it) {
        row.insert(it.key(), it.value());
    }
    updateItunesArtworkResult(result.candidateIndex, row);
}

void BridgeClient::updateItunesArtworkResult(int index, const QVariantMap &row) {
    if (index < 0 || index >= m_itunesArtworkResults.size()) {
        return;
    }
    m_itunesArtworkResults[index] = row;
    emit itunesArtworkChanged();
}

void BridgeClient::resetItunesArtworkTempDir() {
    m_itunesArtworkTempDir.reset();
}

bool BridgeClient::ensureItunesArtworkTempDir() {
    if (m_itunesArtworkTempDir && m_itunesArtworkTempDir->isValid()) {
        return true;
    }

    QString baseDir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (baseDir.trimmed().isEmpty()) {
        baseDir = QDir::tempPath();
    } else {
        baseDir = QDir(baseDir).filePath(QStringLiteral("ferrous"));
    }
    QDir().mkpath(baseDir);

    auto dir = std::make_unique<QTemporaryDir>(
        QDir(baseDir).filePath(QStringLiteral("itunes-artwork-XXXXXX")));
    if (!dir->isValid()) {
        return false;
    }
    dir->setAutoRemove(true);
    m_itunesArtworkTempDir = std::move(dir);
    return true;
}

void BridgeClient::enqueueSearchFrame(quint32 seq, QByteArray payload, qint64 ffiPopMs) {
    {
        std::lock_guard<std::mutex> lock(m_searchApplyMutex);
        if (m_searchPendingInputFrame.has_value()) {
            m_searchInputCoalescedDrops++;
        }
        m_searchPendingInputFrame = SearchWorkerInputFrame{
            seq,
            std::move(payload),
            QDateTime::currentMSecsSinceEpoch(),
            ffiPopMs,
        };
    }
    m_searchApplyCv.notify_one();
}

void BridgeClient::queuePreparedSearchResultsFrame(SearchWorkerOutputFrame frame) {
    {
        std::lock_guard<std::mutex> lock(m_searchOutputMutex);
        if (m_searchPendingOutputFrame.has_value()) {
            m_searchOutputCoalescedDrops++;
        }
        m_searchPendingOutputFrame = std::move(frame);
    }
    QMetaObject::invokeMethod(
        this,
        &BridgeClient::scheduleSearchApplyDispatch,
        Qt::QueuedConnection);
}

void BridgeClient::scheduleSearchApplyDispatch() {
    const int nextDelayMs = searchApplyDispatchDelayMs();
    if (m_searchApplyDispatchTimer.isActive()) {
        const int remaining = m_searchApplyDispatchTimer.remainingTime();
        // If typing is still active, prefer a later dispatch window for coalescing.
        if (nextDelayMs <= remaining) {
            return;
        }
    }
    m_searchApplyDispatchTimer.start(nextDelayMs);
}

void BridgeClient::dispatchPendingSearchApplyFrame() {
    // While the query debounce is active, user input is still in flight.
    // Delay apply to allow superseded frames to coalesce away.
    if (m_globalSearchDebounceTimer.isActive()) {
        scheduleSearchApplyDispatch();
        return;
    }

    SearchWorkerOutputFrame frame;
    {
        std::lock_guard<std::mutex> lock(m_searchOutputMutex);
        if (!m_searchPendingOutputFrame.has_value()) {
            return;
        }
        frame = std::move(*m_searchPendingOutputFrame);
        m_searchPendingOutputFrame.reset();
        frame.coalescedOutputDrops = m_searchOutputCoalescedDrops;
        m_searchOutputCoalescedDrops = 0;
    }

    const bool changed = applyPreparedSearchResultsFrame(std::move(frame));
    if (changed) {
        emit globalSearchResultsChanged();
    }

    {
        std::lock_guard<std::mutex> lock(m_searchOutputMutex);
        if (m_searchPendingOutputFrame.has_value() && !m_searchApplyDispatchTimer.isActive()) {
            m_searchApplyDispatchTimer.start();
        }
    }
}

int BridgeClient::searchApplyDispatchDelayMs() const {
    int delayMs = m_searchApplyDispatchMs;
    if (m_globalSearchDebounceTimer.isActive()) {
        const int remaining = m_globalSearchDebounceTimer.remainingTime();
        if (remaining > 0) {
            delayMs = std::max(delayMs, remaining + 6);
        }
    }
    return std::clamp(delayMs, m_searchApplyDispatchMs, 220);
}

void BridgeClient::scheduleBridgePoll(int delayMs) {
    if (m_ffiBridge == nullptr) {
        return;
    }
    const int clampedDelay = std::max(0, delayMs);
    if (m_bridgeWakeNotifier != nullptr) {
        m_bridgeWakeNotifier->setEnabled(false);
    }
    if (m_bridgePollTimer.isActive()) {
        const int remaining = m_bridgePollTimer.remainingTime();
        if (remaining >= 0 && remaining <= clampedDelay) {
            return;
        }
    }
    m_bridgePollTimer.start(clampedDelay);
}

BridgeClient::BridgePollRunResult BridgeClient::drainBridgeQueues(qint64 budgetMs) {
    BridgePollRunResult result;
    const qint64 clampedBudgetMs = std::max<qint64>(1, budgetMs);
    QElapsedTimer budgetTimer;
    budgetTimer.start();

    const auto budgetAvailable = [&]() {
        return budgetTimer.elapsed() < clampedBudgetMs;
    };
    const auto markBudgetExhaustedIfNeeded = [&]() {
        if (!budgetAvailable()) {
            result.budgetExhausted = true;
            return true;
        }
        return false;
    };

    constexpr int kMaxAnalysisFramesPerPass = 8;
    while (result.processedAnalysisFrames < kMaxAnalysisFramesPerPass) {
        if (markBudgetExhaustedIfNeeded()) {
            break;
        }
        std::size_t len = 0;
        std::uint8_t *framePtr = ferrous_ffi_bridge_pop_analysis_frame(m_ffiBridge, &len);
        if (framePtr == nullptr || len == 0) {
            break;
        }
        result.processedAnalysisFrames++;
        const QByteArray chunk(
            reinterpret_cast<const char *>(framePtr),
            static_cast<qsizetype>(len));
        result.processedAnalysisBytes += chunk.size();
        ferrous_ffi_bridge_free_analysis_frame(framePtr, len);
        processAnalysisBytes(chunk);
    }
    result.analysisCapSaturated = result.processedAnalysisFrames >= kMaxAnalysisFramesPerPass;

    // Drain precomputed spectrogram chunks.
    constexpr int kMaxPrecomputedPerPass = 4;
    for (int pci = 0; pci < kMaxPrecomputedPerPass; ++pci) {
        if (markBudgetExhaustedIfNeeded()) {
            break;
        }
        QElapsedTimer frameTimer;
        frameTimer.start();
        QElapsedTimer popTimer;
        popTimer.start();
        std::size_t len = 0;
        std::uint8_t *ptr = ferrous_ffi_bridge_pop_precomputed_spectrogram(m_ffiBridge, &len);
        const double popCallMs =
            static_cast<double>(popTimer.nsecsElapsed()) / 1'000'000.0;
        if (ptr == nullptr || len == 0) {
            result.precomputedPopMs += popCallMs;
            break;
        }
        result.processedPrecomputedFrames++;
        const QByteArray raw(
            reinterpret_cast<const char *>(ptr),
            static_cast<qsizetype>(len));
        result.processedPrecomputedBytes += raw.size();
        ferrous_ffi_bridge_free_precomputed_spectrogram(ptr, len);
        result.precomputedPopMs +=
            static_cast<double>(popTimer.nsecsElapsed()) / 1'000'000.0;
        const PrecomputedDispatchStats stats =
            parsePrecomputedSpectrogramFrame(raw);
        result.precomputedDispatchMs += stats.dispatchMs;
        result.maxPrecomputedFrameMs =
            std::max(
                result.maxPrecomputedFrameMs,
                static_cast<double>(frameTimer.nsecsElapsed()) / 1'000'000.0);
    }
    result.precomputedCapSaturated =
        result.processedPrecomputedFrames >= kMaxPrecomputedPerPass;
    if (result.processedPrecomputedFrames > 0) {
        FERROUS_SPECTROGRAM_LOGF(
            stderr,
            "[Qt-drain] popped %d precomputed frames\n",
            result.processedPrecomputedFrames);
    }

    constexpr int kMaxSearchFramesPerPass = 4;
    while (!result.budgetExhausted && result.processedSearchFrames < kMaxSearchFramesPerPass) {
        if (markBudgetExhaustedIfNeeded()) {
            break;
        }
        QElapsedTimer popTimer;
        popTimer.start();
        std::size_t len = 0;
        std::uint32_t seq = 0;
        std::uint8_t *searchPtr = ferrous_ffi_bridge_pop_search_results(
            m_ffiBridge,
            &len,
            &seq);
        if (searchPtr == nullptr || len == 0) {
            break;
        }
        result.processedSearchFrames++;
        const QByteArray payload(
            reinterpret_cast<const char *>(searchPtr),
            static_cast<qsizetype>(len));
        ferrous_ffi_bridge_free_search_results(searchPtr, len);
        enqueueSearchFrame(seq, payload, popTimer.elapsed());
    }
    result.searchCapSaturated = result.processedSearchFrames >= kMaxSearchFramesPerPass;

    constexpr int kMaxEventsPerPass = 3;
    while (!result.budgetExhausted && result.processedEvents < kMaxEventsPerPass) {
        if (markBudgetExhaustedIfNeeded()) {
            break;
        }
        std::size_t len = 0;
        std::uint8_t *packetPtr = ferrous_ffi_bridge_pop_binary_event(m_ffiBridge, &len);
        if (packetPtr == nullptr || len == 0) {
            break;
        }
        result.processedEvents++;
        const QByteArray packet(
            reinterpret_cast<const char *>(packetPtr),
            static_cast<qsizetype>(len));
        ferrous_ffi_bridge_free_binary_event(packetPtr, len);

        // A large packet, such as a queue of thousands of tracks, decodes on
        // the worker; the packets after it follow it there, so that the
        // snapshots apply in their order.
        if (packet.size() >= QueueSnapshotWorker::kMinPacketBytes || workerSnapshotsPending()) {
            submitWorkerSnapshot(packet);
            continue;
        }

        BinaryBridgeCodec::DecodedSnapshot decoded;
        QString decodeError;
        if (!BinaryBridgeCodec::decodeSnapshotPacket(packet, &decoded, &decodeError)) {
            reportError(BinaryBridgeCodec::ErrorCategorySystem,
                        i18nc("@info", "invalid bridge packet: %1", decodeError));
            continue;
        }
        processBinarySnapshot(decoded);
    }
    result.eventCapSaturated = result.processedEvents >= kMaxEventsPerPass;

    // Apply snapshots before their separately queued tree frame, so that the
    // library's counts usually match the tree. The sections open in the tree
    // and the saved view come in the tree's own frame: the snapshot sent with
    // it may still be queued, or merged into a later one.
    constexpr int kMaxTreeFramesPerPass = 4;
    while (!result.budgetExhausted && result.processedTreeFrames < kMaxTreeFramesPerPass) {
        if (markBudgetExhaustedIfNeeded()) {
            break;
        }
        std::size_t len = 0;
        std::uint32_t version = 0;
        std::uint8_t *treePtr = ferrous_ffi_bridge_pop_library_tree(m_ffiBridge, &len, &version);
        if (treePtr == nullptr || len == 0) {
            break;
        }
        result.processedTreeFrames++;
        const QByteArray frame(
            reinterpret_cast<const char *>(treePtr),
            static_cast<qsizetype>(len));
        ferrous_ffi_bridge_free_library_tree(treePtr, len);
        BinaryBridgeCodec::DecodedLibraryTree tree;
        QString decodeError;
        if (!BinaryBridgeCodec::decodeLibraryTreeFrame(frame, &tree, &decodeError)) {
            reportError(BinaryBridgeCodec::ErrorCategorySystem,
                        i18nc("@info", "invalid library tree frame: %1", decodeError));
            continue;
        }
        const int versionInt = version > static_cast<std::uint32_t>(std::numeric_limits<int>::max())
            ? std::numeric_limits<int>::max()
            : static_cast<int>(version);
        receiveLibraryTreeFrame(versionInt, tree.rows, tree.view);
    }
    result.treeCapSaturated = result.processedTreeFrames >= kMaxTreeFramesPerPass;

    return result;
}

void BridgeClient::searchApplyWorkerLoop() {
    for (;;) {
        SearchWorkerInputFrame input;
        quint64 coalescedInputDrops = 0;
        {
            std::unique_lock<std::mutex> lock(m_searchApplyMutex);
            m_searchApplyCv.wait(lock, [this]() {
                return m_searchApplyStop || m_searchPendingInputFrame.has_value();
            });
            if (m_searchApplyStop) {
                return;
            }
            if (!m_searchPendingInputFrame.has_value()) {
                continue;
            }
            input = std::move(*m_searchPendingInputFrame);
            m_searchPendingInputFrame.reset();
            coalescedInputDrops = m_searchInputCoalescedDrops;
            m_searchInputCoalescedDrops = 0;
        }

        QElapsedTimer workerTimer;
        workerTimer.start();

        BinaryBridgeCodec::DecodedSearchResults decoded;
        QString decodeError;
        QElapsedTimer decodeTimer;
        decodeTimer.start();
        const bool decodedOk =
            BinaryBridgeCodec::decodeSearchResultsFrame(input.payload, &decoded, &decodeError);
        const qint64 decodeMs = decodeTimer.elapsed();
        if (decodedOk && input.seq != 0) {
            decoded.seq = input.seq;
        }

        SearchWorkerOutputFrame out;
        out.seq = decoded.seq;
        out.suggestion = decoded.suggestion;
        out.refresh = decoded.refresh;
        out.decodeError = decodedOk ? QString{} : decodeError;
        out.ffiPoppedAtMs = input.ffiPoppedAtMs;
        out.ffiPopMs = input.ffiPopMs;
        out.decodeMs = decodeMs;
        out.coalescedInputDrops = coalescedInputDrops;

        if (decodedOk) {
            for (auto total : decoded.totals) out.totals.push_back(total);
            QElapsedTimer materializeTimer;
            materializeTimer.start();
            QHash<QString, QString> coverUrlCache;
            coverUrlCache.reserve(decoded.rows.size());
            const auto coverUrlForSearchRow = [&coverUrlCache](
                const QString &coverPath, quint64 coverStamp) {
                if (coverPath.isEmpty()) {
                    return QString{};
                }
                const QString key = QString::number(coverStamp) + QLatin1Char('|') + coverPath;
                const auto existing = coverUrlCache.constFind(key);
                if (existing != coverUrlCache.constEnd()) {
                    return existing.value();
                }
                const QString coverUrl = searchCoverUrlFast(coverPath, coverStamp);
                coverUrlCache.insert(key, coverUrl);
                return coverUrl;
            };
            QVector<GlobalSearchResultsModel::SearchDisplayRow> artistRows;
            QVector<GlobalSearchResultsModel::SearchDisplayRow> albumRows;
            QVector<GlobalSearchResultsModel::SearchDisplayRow> trackRows;
            artistRows.reserve(decoded.rows.size());
            albumRows.reserve(decoded.rows.size());
            trackRows.reserve(decoded.rows.size());
            if (m_publishLegacySearchLists) {
                out.artistRows.reserve(decoded.rows.size());
                out.albumRows.reserve(decoded.rows.size());
                out.trackRows.reserve(decoded.rows.size());
            }
            for (const auto &row : decoded.rows) {
                QString rowTypeLabel;
                switch (row.rowType) {
                case BinaryBridgeCodec::SearchRowArtist:
                    rowTypeLabel = QStringLiteral("artist");
                    break;
                case BinaryBridgeCodec::SearchRowAlbum:
                    rowTypeLabel = QStringLiteral("album");
                    break;
                case BinaryBridgeCodec::SearchRowTrack:
                    rowTypeLabel = QStringLiteral("track");
                    break;
                default:
                    break;
                }
                if (rowTypeLabel.isEmpty()) {
                    continue;
                }

                GlobalSearchResultsModel::SearchDisplayRow item;
                item.kind = QStringLiteral("item");
                item.rowType = rowTypeLabel;
                item.score = row.score;
                item.matchDetail = row.matchDetail;
                item.label = row.label;
                item.artist = row.artist;
                item.album = row.album;
                item.rootLabel = row.rootLabel;
                item.genre = row.genre;
                item.coverPath = row.coverPath;
                item.coverUrl = coverUrlForSearchRow(row.coverPath, row.coverStamp);
                item.artistKey = row.artistKey;
                item.albumKey = row.albumKey;
                item.sectionKey = row.sectionKey;
                item.trackKey = row.trackKey;
                item.trackPath = row.trackPath;
                item.year = row.year;
                item.trackNumber = row.trackNumber;
                item.count = row.count;
                item.lengthSeconds = row.lengthSeconds;
                // –:–– when not known, as the queue writes it.
                item.lengthText = BridgeClient::formatDurationCompact(static_cast<double>(row.lengthSeconds));

                QVariantMap legacyItem;
                if (m_publishLegacySearchLists) {
                    legacyItem.insert(QStringLiteral("rowType"), row.rowType);
                    legacyItem.insert(QStringLiteral("score"), row.score);
                    legacyItem.insert(QStringLiteral("label"), row.label);
                    legacyItem.insert(QStringLiteral("artist"), row.artist);
                    legacyItem.insert(QStringLiteral("album"), row.album);
                    legacyItem.insert(QStringLiteral("rootLabel"), row.rootLabel);
                    legacyItem.insert(QStringLiteral("genre"), row.genre);
                    legacyItem.insert(QStringLiteral("count"), row.count);
                    legacyItem.insert(QStringLiteral("coverPath"), row.coverPath);
                    legacyItem.insert(QStringLiteral("coverUrl"), item.coverUrl);
                    legacyItem.insert(QStringLiteral("artistKey"), row.artistKey);
                    legacyItem.insert(QStringLiteral("albumKey"), row.albumKey);
                    legacyItem.insert(QStringLiteral("sectionKey"), row.sectionKey);
                    legacyItem.insert(QStringLiteral("trackKey"), row.trackKey);
                    legacyItem.insert(QStringLiteral("trackPath"), row.trackPath);
                    if (row.year != std::numeric_limits<int>::min()) {
                        legacyItem.insert(QStringLiteral("year"), row.year);
                    } else {
                        legacyItem.insert(QStringLiteral("year"), QVariant{});
                    }
                    if (row.trackNumber > 0) {
                        legacyItem.insert(QStringLiteral("trackNumber"), row.trackNumber);
                    } else {
                        legacyItem.insert(QStringLiteral("trackNumber"), QVariant{});
                    }
                    legacyItem.insert(QStringLiteral("lengthSeconds"), row.lengthSeconds);
                    legacyItem.insert(QStringLiteral("lengthText"), item.lengthText);
                }
                switch (row.rowType) {
                case BinaryBridgeCodec::SearchRowArtist:
                    artistRows.push_back(std::move(item));
                    if (m_publishLegacySearchLists) {
                        out.artistRows.push_back(std::move(legacyItem));
                    }
                    break;
                case BinaryBridgeCodec::SearchRowAlbum:
                    albumRows.push_back(std::move(item));
                    if (m_publishLegacySearchLists) {
                        out.albumRows.push_back(std::move(legacyItem));
                    }
                    break;
                case BinaryBridgeCodec::SearchRowTrack:
                    trackRows.push_back(std::move(item));
                    if (m_publishLegacySearchLists) {
                        out.trackRows.push_back(std::move(legacyItem));
                    }
                    break;
                default:
                    break;
                }
            }
            const auto appendSection = [&out](
                                           const QString &title,
                                           const QString &rowType,
                                           const QVector<GlobalSearchResultsModel::SearchDisplayRow> &sourceRows) {
                if (sourceRows.isEmpty()) {
                    return;
                }
                GlobalSearchResultsModel::SearchDisplayRow sectionRow;
                sectionRow.kind = QStringLiteral("section");
                sectionRow.sectionTitle = title;
                sectionRow.rowType = rowType;
                out.displayRows.push_back(std::move(sectionRow));

                GlobalSearchResultsModel::SearchDisplayRow columnsRow;
                columnsRow.kind = QStringLiteral("columns");
                columnsRow.rowType = rowType;
                out.displayRows.push_back(std::move(columnsRow));

                out.displayRows.reserve(out.displayRows.size() + sourceRows.size());
                for (const auto &source : sourceRows) {
                    out.displayRows.push_back(source);
                }
            };
            out.artistCount = artistRows.size();
            out.albumCount = albumRows.size();
            out.trackCount = trackRows.size();
            out.displayRows.reserve(
                artistRows.size() + albumRows.size() + trackRows.size() + 6);
            appendSection(QStringLiteral("Artists"), QStringLiteral("artist"), artistRows);
            appendSection(QStringLiteral("Albums"), QStringLiteral("album"), albumRows);
            appendSection(QStringLiteral("Tracks"), QStringLiteral("track"), trackRows);
            out.materializeMs = materializeTimer.elapsed();
        }

        out.workerTotalMs = workerTimer.elapsed();
        queuePreparedSearchResultsFrame(std::move(out));
    }
}

void BridgeClient::resetPollChanges() {
    m_pollPlaybackChanged = false;
    m_pollTrackIdentityChanged = false;
    m_pollTrackMetadataChanged = false;
    m_pollSnapshotChanged = false;
    m_pollQueueChanged = false;
    m_pollLibraryChanged = false;
    m_pollLibraryScanChanged = false;
    m_pollLastFmScrobbleChanged = false;
}

void BridgeClient::emitScheduledNowPlayingChanges() {
    // Each scheduled call finds its change told and does nothing. In the
    // scheduled calls' order: the playback state first, as the stopped
    // track's spectrogram reset compares the track before the identity
    // handler records it.
    if (m_playbackChangedPending) {
        m_playbackChangedPending = false;
        emit playbackChanged();
    }
    if (m_trackIdentityChangedPending) {
        m_trackIdentityChangedPending = false;
        emit trackIdentityChanged();
    }
    if (m_trackMetadataChangedPending) {
        m_trackMetadataChangedPending = false;
        // As the scheduled call does (scheduleTrackMetadataChanged).
        if (auto *engine = qmlEngine(this)) {
            engine->collectGarbage();
        }
        emit trackMetadataChanged();
    }
}

void BridgeClient::schedulePollChanges() {
    if (m_pollPlaybackChanged) {
        schedulePlaybackChanged();
    }
    if (m_pollTrackIdentityChanged) {
        scheduleTrackIdentityChanged();
    }
    if (m_pollTrackMetadataChanged) {
        scheduleTrackMetadataChanged();
    }
    if (m_pollSnapshotChanged) {
        scheduleSnapshotChanged();
    }
    // The rows changed in this poll, and its views draw them at the next
    // frame, so the count, totals and playing row that go with them are
    // told now. A burst of snapshots in one poll still tells them once.
    // What plays changed with them is the same state: the playback, the
    // track and its tags are told with them, before them, so that no frame
    // shows the queue's playing row beside a sidebar that still says
    // "Nothing playing" and a status bar that still says nothing plays (on
    // First Play, the queue's amber came a pass or two before them).
    if (m_pollQueueChanged) {
        m_pollQueueChanged = false;
        emitScheduledNowPlayingChanges();
        emit queueChanged();
    }
    if (m_pollLibraryChanged) {
        scheduleLibraryChanged();
    }
    if (m_pollLibraryScanChanged) {
        scheduleLibraryScanChanged();
    }
    if (m_pollLastFmScrobbleChanged) {
        scheduleLastFmScrobbleChanged();
    }
}

bool BridgeClient::workerSnapshotsPending() const {
    return m_snapshotWorker->pendingCount() > 0;
}

void BridgeClient::submitWorkerSnapshot(QByteArray packet) {
    const quint64 sequence = m_snapshotWorker->submit(std::move(packet));
    if (sequence != 0) {
        m_lastWorkerSnapshot = sequence;
    }
}

void BridgeClient::receiveLibraryTreeFrame(int version,
                                           const QByteArray &treeBytes,
                                           const BinaryBridgeCodec::DecodedLibraryView &view) {
    // A tree frame taken while snapshots before it decode on the worker
    // waits here for them. It is taken all the same: the bridge signals its
    // wake-up again for as long as a frame is left in its queues. Each tree
    // is the whole library, so a newer one replaces one held, and waits for
    // the snapshots before it, which include the held one's.
    if (workerSnapshotsPending() || m_deferredTreeFrame.has_value()) {
        m_deferredTreeFrame = DeferredTreeFrame{version, treeBytes, view, m_lastWorkerSnapshot};
        return;
    }
    applyLibraryTreeFrame(version, treeBytes, view);
}

void BridgeClient::applyDeferredTreeFrame(quint64 appliedSequence, bool all) {
    if (!m_deferredTreeFrame.has_value()
        || (!all && m_deferredTreeFrame->afterSnapshot > appliedSequence)) {
        return;
    }
    DeferredTreeFrame frame = std::move(*m_deferredTreeFrame);
    m_deferredTreeFrame.reset();
    applyLibraryTreeFrame(frame.version, frame.bytes, frame.view);
}

void BridgeClient::applyWorkerSnapshots() {
    std::vector<QueueSnapshotWorker::Result> ready = m_snapshotWorker->takeReady();
    if (ready.empty() && !m_deferredTreeFrame.has_value()) {
        return;
    }
    resetPollChanges();
    for (QueueSnapshotWorker::Result &result : ready) {
        if (!result.ok) {
            reportError(BinaryBridgeCodec::ErrorCategorySystem,
                        i18nc("@info", "invalid bridge packet: %1", result.error));
        } else {
            processBinarySnapshot(result.snapshot, &result.rows);
        }
        // The tree that came after this snapshot, before the next. The
        // sequence numbers go on across generations, so a snapshot dropped
        // with its generation holds back no tree after a later one.
        applyDeferredTreeFrame(result.sequence, false);
    }
    // Once none is pending, every snapshot submitted before the tree was
    // applied, or dropped with its generation.
    applyDeferredTreeFrame(0, !workerSnapshotsPending());
    schedulePollChanges();
}

void BridgeClient::pollInProcessBridge() {
    if (m_ffiBridge == nullptr) {
        return;
    }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    QElapsedTimer pollTimer;
    pollTimer.start();
#endif

    resetPollChanges();
    const BridgePollRunResult run = drainBridgeQueues(m_bridgePollBudgetMs);
    // After the drain, so the wake fd is ready again only for what is still
    // queued, which the next poll takes.
    ferrous_ffi_bridge_ack_wakeup(m_ffiBridge);
    schedulePollChanges();

    if (m_ffiBridge != nullptr) {
        if (run.shouldContinueImmediately()) {
            scheduleBridgePoll(0);
        } else if (m_bridgeWakeNotifier != nullptr) {
            m_bridgeWakeNotifier->setEnabled(true);
        } else if (m_connected) {
            scheduleBridgePoll(16);
        }
    }

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        const double pollMs = static_cast<double>(pollTimer.nsecsElapsed()) / 1'000'000.0;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const bool saturated = run.shouldContinueImmediately();
        if ((pollMs >= 6.0 || saturated)
            && shouldEmitUiProfileLog(nowMs, &m_lastBridgePollProfileLogMs, 200)) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("ui-prof"),
                QStringLiteral(
                    "bridge_poll ms=%1 analysis_frames=%2 analysis_kb=%3 tree_frames=%4 search_frames=%5 events=%6 budget_exhausted=%7 saturated=%8 wake_notifier=%9 timer_active=%10")
                    .arg(pollMs, 0, 'f', 2)
                    .arg(run.processedAnalysisFrames)
                    .arg(static_cast<double>(run.processedAnalysisBytes) / 1024.0, 0, 'f', 1)
                    .arg(run.processedTreeFrames)
                    .arg(run.processedSearchFrames)
                    .arg(run.processedEvents)
                    .arg(run.budgetExhausted ? 1 : 0)
                    .arg(saturated ? 1 : 0)
                    .arg(m_bridgeWakeNotifier != nullptr ? 1 : 0)
                    .arg(m_bridgePollTimer.isActive() ? 1 : 0));
        }
    }
#endif
}

QString BridgeClient::playbackState() const {
    return m_playbackState;
}

QString BridgeClient::durationText() const {
    return m_durationText;
}

double BridgeClient::durationSeconds() const {
    return m_durationSeconds;
}

double BridgeClient::volume() const {
    return m_volume;
}

int BridgeClient::queueLength() const {
    return m_queueLength;
}

double BridgeClient::queueUndoId() const {
    return static_cast<double>(m_queueUndoId);
}

int BridgeClient::queueUndoKind() const {
    return m_queueUndoKind;
}

double BridgeClient::queueRedoId() const {
    return static_cast<double>(m_queueRedoId);
}

int BridgeClient::queueRedoKind() const {
    return m_queueRedoKind;
}

QString BridgeClient::queueDurationText() const {
    return m_queueDurationText;
}

QObject *BridgeClient::queueRows() const {
    return const_cast<QueueRowsModel *>(&m_queueRowsModel);
}

int BridgeClient::selectedQueueIndex() const {
    return m_selectedQueueIndex;
}

int BridgeClient::playingQueueIndex() const {
    return m_playingQueueIndex;
}

QString BridgeClient::playingQueueLengthText() const {
    return m_playingQueueLengthText;
}

QString BridgeClient::currentTrackPath() const {
    return m_currentTrackPath;
}

QString BridgeClient::currentTrackCoverPath() const {
    return m_currentTrackCoverPath;
}

QVariant BridgeClient::currentTrackCoverNamed() const {
    return m_currentTrackCoverNamed;
}

QString BridgeClient::currentTrackTitle() const {
    return m_currentTrackTitle;
}

QString BridgeClient::currentTrackArtist() const {
    return m_currentTrackArtist;
}

QString BridgeClient::currentTrackAlbum() const {
    return m_currentTrackAlbum;
}

QString BridgeClient::currentTrackAlbumArtist() const {
    return m_currentTrackAlbumArtist;
}

QString BridgeClient::currentTrackGenre() const {
    return m_currentTrackGenre;
}

QVariant BridgeClient::currentTrackYear() const {
    return m_currentTrackYear;
}

int BridgeClient::currentTrackNumber() const {
    return m_currentTrackNumber;
}

int BridgeClient::currentTrackTotal() const {
    return m_currentTrackTotal;
}

QString BridgeClient::currentTrackFormatLabel() const {
    return m_currentTrackFormatLabel;
}

QString BridgeClient::currentTrackChannelLayoutText() const {
    return channelLayoutText(m_currentTrackChannels, currentTrackChannelLabels());
}

QString BridgeClient::currentTrackChannelLayoutIconKey() const {
    return channelLayoutIconKey(m_currentTrackChannels, currentTrackChannelLabels());
}

bool BridgeClient::moggLayoutAvailable() const {
    return m_currentTrackChannels > 2 && m_currentTrackPath.endsWith(QLatin1StringView(".mogg"), Qt::CaseInsensitive);
}

void BridgeClient::setAutomaticMoggLayout(bool automatic) {
    if (m_currentTrackToken && moggLayoutAvailable() && automatic != m_automaticMoggLayout)
        sendBinaryCommand(BinaryBridgeCodec::encodeMoggMode(m_currentTrackToken, automatic));
}

QStringList BridgeClient::currentTrackChannelLabels() const {
    // Keep the decoded positions for switching back without another probe.
    if (moggLayoutAvailable() && !m_automaticMoggLayout) return {};
    return m_currentTrackChannelLabels;
}

QStringList BridgeClient::currentTrackTreeKeys() const {
    return m_currentTrackTreeKeys;
}

QString BridgeClient::currentTrackLibraryPath() const {
    return m_currentTrackLibraryPath;
}

int BridgeClient::currentTrackChannels() const {
    return m_currentTrackChannels;
}

int BridgeClient::currentTrackSampleRateHz() const {
    return m_currentTrackSampleRateHz;
}

int BridgeClient::currentTrackBitDepth() const {
    return m_currentTrackBitDepth;
}

int BridgeClient::currentTrackCurrentBitrateKbps() const {
    return m_currentTrackCurrentBitrateKbps;
}

QByteArray BridgeClient::waveformPeaksPacked() const {
    return m_waveformPeaksPacked;
}

// The waveform state held is that of the last analysis frame, whichever
// track's: playback and analysis are drained apart, so a frame can come
// before the playback that tells of its track, or a track change before
// the new track's first frame. It is the current track's only while their
// tokens match (or the frame's is not known); otherwise the current track
// covers nothing yet, or no track plays (token 0, the queue emptied), and
// the seek bar shows its empty line rather than another track's waveform. The frame is kept, for when its track's playback comes:
// a whole waveform read from the cache is sent once.
bool BridgeClient::analysisIsCurrentTrack() const {
    return m_waveformTrackToken == 0 || m_waveformTrackToken == m_currentTrackToken;
}

double BridgeClient::waveformCoverageSeconds() const {
    return analysisIsCurrentTrack() ? m_waveformCoverageSeconds : 0.0;
}

bool BridgeClient::waveformComplete() const {
    return analysisIsCurrentTrack() && m_waveformComplete;
}

bool BridgeClient::waveformEndsEarly() const {
    return analysisIsCurrentTrack() && m_waveformEndsEarly;
}

int BridgeClient::sampleRateHz() const {
    return m_sampleRateHz;
}

int BridgeClient::fftSize() const {
    return m_fftSize;
}

int BridgeClient::spectrogramViewMode() const {
    return m_spectrogramViewMode.value_or(0);
}

int BridgeClient::spectrogramDisplayMode() const {
    return m_spectrogramDisplayMode;
}

int BridgeClient::viewerFullscreenMode() const {
    return m_viewerFullscreenMode;
}

bool BridgeClient::preventDisplaySleepInFullscreen() const {
    return m_preventDisplaySleepInFullscreen;
}

bool BridgeClient::showFullscreenTitleStrip() const {
    return m_showFullscreenTitleStrip;
}

bool BridgeClient::stretchShortTracks() const {
    return m_stretchShortTracks;
}

double BridgeClient::dbRange() const {
    return m_dbRange;
}

bool BridgeClient::logScale() const {
    return m_logScale;
}

int BridgeClient::repeatMode() const {
    return m_repeatMode;
}

bool BridgeClient::shuffleEnabled() const {
    return m_shuffleEnabled;
}

quint64 BridgeClient::mutedChannelsMask() const {
    return m_mutedChannelsMask;
}

QList<bool> BridgeClient::mutedChannels() const {
    QList<bool> muted(64);
    for (int channel = 0; channel < 64; ++channel) {
        muted[channel] = (m_mutedChannelsMask & (1ULL << channel)) != 0;
    }
    return muted;
}

quint64 BridgeClient::soloedChannelsMask() const {
    return m_soloedChannelsMask;
}

QList<bool> BridgeClient::soloedChannels() const {
    QList<bool> soloed(64);
    for (int channel = 0; channel < 64; ++channel) {
        soloed[channel] = (m_soloedChannelsMask & (1ULL << channel)) != 0;
    }
    return soloed;
}

int BridgeClient::channelButtonsVisibility() const {
    return m_channelButtonsVisibility;
}

bool BridgeClient::showLevelMeter() const {
    return m_showLevelMeter;
}

bool BridgeClient::showFps() const {
    return m_showFps;
}

bool BridgeClient::showSpectrogramCrosshair() const {
    return m_showSpectrogramCrosshair;
}

bool BridgeClient::showSpectrogramScale() const {
    return m_showSpectrogramScale;
}

bool BridgeClient::showFrequencyLegend() const {
    return m_showFrequencyLegend;
}

bool BridgeClient::spectrogramZoomEnabled() const {
    return m_spectrogramZoomEnabled;
}

bool BridgeClient::spectrogramFrequencyCap() const {
    return m_spectrogramFrequencyCap;
}

bool BridgeClient::systemMediaControlsEnabled() const {
    return m_systemMediaControlsEnabled;
}

bool BridgeClient::libraryWatchEnabled() const {
    return m_libraryWatchEnabled;
}

QVariantMap BridgeClient::queueColumnWidths() const {
    QVariantMap widths;
    const auto insert = [&widths](const QString &column, quint16 width) {
        if (width > 0) {
            widths.insert(column, int(width));
        }
    };
    insert(QStringLiteral("artist"), m_queueColumnWidths.artist);
    insert(QStringLiteral("album"), m_queueColumnWidths.album);
    insert(QStringLiteral("length"), m_queueColumnWidths.length);
    return widths;
}

QVariantMap BridgeClient::keyboardShortcuts() const {
    QVariantMap shortcuts;
    for (auto it = m_keyboardShortcuts.cbegin(); it != m_keyboardShortcuts.cend(); ++it) {
        shortcuts.insert(it.key(), it.value());
    }
    return shortcuts;
}

bool BridgeClient::lastFmScrobblingEnabled() const {
    return m_lastFmScrobblingEnabled;
}

bool BridgeClient::lastFmBuildConfigured() const {
    return m_lastFmBuildConfigured;
}

QString BridgeClient::lastFmUsername() const {
    return m_lastFmUsername;
}

int BridgeClient::lastFmAuthState() const {
    return m_lastFmAuthState;
}

int BridgeClient::lastFmPendingScrobbleCount() const {
    return m_lastFmPendingScrobbleCount;
}

QString BridgeClient::lastFmStatusText() const {
    return m_lastFmStatusText;
}

int BridgeClient::lastFmDroppedScrobbleCount() const {
    return m_lastFmDroppedScrobbleCount;
}

bool BridgeClient::lastFmShowScrobbleProgress() const {
    return m_lastFmShowScrobbleProgress;
}

bool BridgeClient::lastFmNowPlayingShortTracks() const {
    return m_lastFmNowPlayingShortTracks;
}

bool BridgeClient::lastFmSendScrobblesAtPlayEnd() const {
    return m_lastFmSendScrobblesAtPlayEnd;
}

int BridgeClient::replayGainMode() const {
    return m_replayGainMode;
}

double BridgeClient::replayGainPreampDb() const {
    return m_replayGainPreampDb;
}

double BridgeClient::replayGainUntaggedDb() const {
    return m_replayGainUntaggedDb;
}

bool BridgeClient::showReplayGainInStatusBar() const {
    return m_showReplayGainInStatusBar;
}

int BridgeClient::replayGainSource() const {
    return m_replayGainSource;
}

double BridgeClient::replayGainSourceDb() const {
    return m_replayGainSourceDb;
}

double BridgeClient::replayGainAppliedPreampDb() const {
    return m_replayGainAppliedPreampDb;
}

double BridgeClient::replayGainAppliedDb() const {
    return m_replayGainAppliedDb;
}

bool BridgeClient::replayGainPeakLimited() const {
    return m_replayGainPeakLimited;
}

int BridgeClient::replayGainAuto() const {
    return m_replayGainAuto;
}

bool BridgeClient::lastFmScrobblingPaused() const {
    return m_lastFmScrobblingPaused;
}

int BridgeClient::lastFmScrobbleState() const {
    return m_lastFmScrobbleState;
}

int BridgeClient::lastFmScrobbleIneligibility() const {
    return m_lastFmScrobbleIneligibility;
}

int BridgeClient::lastFmScrobbleListenedMs() const {
    return m_lastFmScrobbleListenedMs;
}

int BridgeClient::lastFmScrobbleThresholdMs() const {
    return m_lastFmScrobbleThresholdMs;
}

QString BridgeClient::lastFmScrobbleMessage() const {
    return m_lastFmScrobbleMessage;
}

QStringList BridgeClient::libraryAlbums() const {
    return m_libraryAlbums;
}

QByteArray BridgeClient::libraryTreeBinary() const {
    return m_libraryTreeBinary;
}

int BridgeClient::libraryVersion() const {
    return m_libraryVersion;
}

bool BridgeClient::libraryScanInProgress() const {
    return m_libraryScanInProgress;
}

bool BridgeClient::libraryLoaded() const {
    return m_libraryLoaded;
}

int BridgeClient::libraryRootCount() const {
    return m_libraryRootCount;
}

int BridgeClient::libraryTrackCount() const {
    return m_libraryTrackCount;
}

int BridgeClient::libraryArtistCount() const {
    return m_libraryArtistCount;
}

int BridgeClient::libraryAlbumCount() const {
    return m_libraryAlbumCount;
}

QStringList BridgeClient::libraryExpandedKeys() const {
    return m_libraryExpandedKeys;
}

bool BridgeClient::libraryViewStateAvailable() const {
    return m_libraryViewStateAvailable;
}

QString BridgeClient::libraryViewSelectionKey() const {
    return m_libraryViewSelectionKey;
}

QString BridgeClient::libraryViewAnchorKey() const {
    return m_libraryViewAnchorKey;
}

double BridgeClient::libraryViewAnchorOffset() const {
    return m_libraryViewAnchorOffset;
}

QStringList BridgeClient::libraryRoots() const {
    return m_libraryRoots;
}

QVariantList BridgeClient::libraryRootEntries() const {
    return m_libraryRootEntries;
}

int BridgeClient::librarySortMode() const {
    return m_librarySortMode;
}

QString BridgeClient::fileBrowserName() const {
    return m_fileBrowserName;
}

int BridgeClient::libraryScanRootsCompleted() const {
    return m_libraryScanRootsCompleted;
}

int BridgeClient::libraryScanRootsTotal() const {
    return m_libraryScanRootsTotal;
}

int BridgeClient::libraryScanDiscovered() const {
    return m_libraryScanDiscovered;
}

int BridgeClient::libraryScanProcessed() const {
    return m_libraryScanProcessed;
}

int BridgeClient::libraryScanTotal() const {
    return m_libraryScanTotal;
}

double BridgeClient::libraryScanFilesPerSecond() const {
    return m_libraryScanFilesPerSecond;
}

double BridgeClient::libraryScanEtaSeconds() const {
    return m_libraryScanEtaSeconds;
}

QVariantList BridgeClient::globalSearchArtistResults() const {
    return m_globalSearchArtistResults;
}

QVariantList BridgeClient::globalSearchAlbumResults() const {
    return m_globalSearchAlbumResults;
}

QVariantList BridgeClient::globalSearchTrackResults() const {
    return m_globalSearchTrackResults;
}

int BridgeClient::globalSearchArtistCount() const {
    return m_globalSearchArtistCount;
}

int BridgeClient::globalSearchAlbumCount() const {
    return m_globalSearchAlbumCount;
}

int BridgeClient::globalSearchTrackCount() const {
    return m_globalSearchTrackCount;
}

quint32 BridgeClient::globalSearchSeq() const {
    return m_globalSearchSeq;
}

bool BridgeClient::globalSearchModelRetained() const {
    return m_globalSearchModelRetained;
}

QObject *BridgeClient::globalSearchModel() const {
    return const_cast<GlobalSearchResultsModel *>(&m_globalSearchModel);
}

QVariantMap BridgeClient::itunesArtworkTarget() const {
    return m_itunesArtworkTarget;
}

QVariantList BridgeClient::itunesArtworkResults() const {
    return m_itunesArtworkResults;
}

bool BridgeClient::itunesArtworkLoading() const {
    return m_itunesArtworkLoading;
}

QString BridgeClient::itunesArtworkStatusText() const {
    return m_itunesArtworkStatusText;
}

bool BridgeClient::itunesArtworkFailed() const {
    return !m_itunesArtworkErrorText.isEmpty();
}

QString BridgeClient::itunesArtworkErrorText() const {
    return m_itunesArtworkErrorText;
}

QString BridgeClient::diagnosticsText() const {
    return m_diagnosticsLines.join(QLatin1Char('\n'));
}

QString BridgeClient::diagnosticsLogPath() const {
    return m_diagnosticsLogPath;
}

bool BridgeClient::connected() const {
    return m_connected;
}

QString BridgeClient::backendFailure() const {
    return m_backendFailure;
}

void BridgeClient::setBackendFailure(const QString &message) {
    if (!m_backendFailure.isEmpty()) {
        return;
    }
    m_backendFailure = message;
    if (savingPlaylist()) {
        m_playlistDestination.clear();
        emit savingPlaylistChanged();
    }
    logDiagnostic(QStringLiteral("bridge"), QStringLiteral("backend stopped: %1").arg(message));
    emit backendFailureChanged();
}

void BridgeClient::play() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=play state=%1 current_path=%2 playing_index=%3 selected_index=%4")
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdPlay));
}

void BridgeClient::pause() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=pause state=%1 current_path=%2 playing_index=%3 selected_index=%4")
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdPause));
}

void BridgeClient::stop() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=stop state=%1 current_path=%2 playing_index=%3 selected_index=%4")
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdStop));
}

void BridgeClient::next() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=next state=%1 current_path=%2 playing_index=%3 selected_index=%4")
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdNext));
}

void BridgeClient::previous() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=previous state=%1 current_path=%2 playing_index=%3 selected_index=%4")
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdPrevious));
}

bool BridgeClient::beginScrub(double seconds, double rate) {
    if (!m_currentTrackToken || !std::isfinite(seconds) || seconds < 0.0
        || !std::isfinite(rate) || std::abs(rate) > 1.0
        || (m_durationSeconds > 0 && seconds > m_durationSeconds)) {
        return false;
    }
    const quint64 id = ++m_scrubSerial;
    if (!sendBinaryCommand(BinaryBridgeCodec::encodeScrub(
            BinaryBridgeCodec::CmdBeginScrub, id, rate, m_currentTrackToken, seconds))) {
        return false;
    }
    m_requestedScrub = id;
    return true;
}

void BridgeClient::setScrubRate(double rate) {
    if (m_requestedScrub && std::isfinite(rate) && std::abs(rate) <= 1.0) {
        sendBinaryCommand(BinaryBridgeCodec::encodeScrub(
            BinaryBridgeCodec::CmdScrubRate, m_requestedScrub, rate));
    }
}

void BridgeClient::endScrub() {
    if (m_requestedScrub) {
        sendBinaryCommand(BinaryBridgeCodec::encodeScrub(
            BinaryBridgeCodec::CmdEndScrub, m_requestedScrub));
        m_requestedScrub = 0;
    }
}

void BridgeClient::seek(double seconds) {
    // Play starts a stopped track from its beginning, so a stopped track is
    // not seekable; the engine ignores such a seek too.
    if (m_playbackState == QStringLiteral("Stopped") || !std::isfinite(seconds)) {
        return;
    }
    const double target = std::max(0.0, seconds);
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    SpectrogramSeekTrace::noteSeekIssued(target);
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=seek target_s=%1 state=%2 current_path=%3 playing_index=%4 selected_index=%5")
                .arg(target, 0, 'f', 3)
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    if (!sendBinaryCommand(BinaryBridgeCodec::encodeCommandF64(BinaryBridgeCodec::CmdSeek, target))) {
        return;
    }
    // Snapshots describe playback before this seek until the engine is done
    // with it; the clock shows the target meanwhile.
    m_pendingSeek = true;
    m_pendingSeekTargetSeconds = target;
    m_pendingSeekSerial = ++m_seeksSent;
    m_playbackClock->holdAt(target);
}

// The volume shows what was asked for from the time it is asked for, as
// the other settings do, rather than a round trip later: the mute button's
// unmute showed the slider at 0 and the muted glyph for some 50 ms, until a
// snapshot brought the restored volume. Snapshots that the backend
// built before it took the request leave it as it is; see applySnapshot.
void BridgeClient::setVolume(double value) {
    if (!std::isfinite(value)) {
        return;
    }
    const double volume = std::clamp(value, 0.0, 1.0);
    if (!sendBinaryCommand(BinaryBridgeCodec::encodeCommandF64(BinaryBridgeCodec::CmdSetVolume, volume))) {
        return;
    }
    ++m_volumeRequestsSent;
    if (m_volume != volume) {
        m_volume = volume;
        emit volumeChanged();
        scheduleSnapshotChanged();
    }
}

void BridgeClient::setFftSize(int value) {
    const int clamped = std::clamp(value, 512, 8192);
    if (m_fftSize != clamped) {
        m_fftSize = clamped;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU32(
        BinaryBridgeCodec::CmdSetFftSize,
        static_cast<quint32>(clamped)));
}

void BridgeClient::setSpectrogramViewMode(int value) {
    const int clamped = std::clamp(value, 0, 1);
    if (m_spectrogramViewMode != clamped) {
        m_spectrogramViewMode = clamped;
        scheduleSnapshotChanged();
    }
    notifySpectrogramViewMode();
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramViewMode,
        static_cast<quint8>(clamped)));
}

void BridgeClient::setSpectrogramDisplayMode(int value) {
    const int clamped = std::clamp(value, 0, 1);
    if (m_spectrogramDisplayMode != clamped) {
        m_spectrogramDisplayMode = clamped;
        scheduleSnapshotChanged();
    }
    // The views take the mode before the backend does: the columns its
    // worker sends for the mode come to them straight from the bridge, and
    // a view that took them for the other mode's would misplace them.
    notifySpectrogramDisplayMode();
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramDisplayMode,
        static_cast<quint8>(clamped)));
}

void BridgeClient::setViewerFullscreenMode(int value) {
    const int clamped = std::clamp(value, 0, 1);
    if (m_viewerFullscreenMode != clamped) {
        m_viewerFullscreenMode = clamped;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetViewerFullscreenMode,
        static_cast<quint8>(clamped)));
}

void BridgeClient::setPreventDisplaySleepInFullscreen(bool value) {
    if (m_preventDisplaySleepInFullscreen != value) {
        m_preventDisplaySleepInFullscreen = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetPreventDisplaySleepInFullscreen,
        static_cast<quint8>(value)));
}

void BridgeClient::setShowFullscreenTitleStrip(bool value) {
    if (m_showFullscreenTitleStrip != value) {
        m_showFullscreenTitleStrip = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetShowFullscreenTitleStrip,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setStretchShortTracks(bool value) {
    if (m_stretchShortTracks != value) {
        m_stretchShortTracks = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetStretchShortTracks,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setDbRange(double value) {
    // The range the backend keeps (src/frontend_bridge/commands.rs).
    const double clamped = std::clamp(value, 50.0, 150.0);
    if (!qFuzzyCompare(m_dbRange + 1.0, clamped + 1.0)) {
        m_dbRange = clamped;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandF32(
        BinaryBridgeCodec::CmdSetDbRange,
        static_cast<float>(clamped)));
}

QVariantMap BridgeClient::settingDefaults() const {
    // The decoder's defaults are the backend's, for settings a snapshot
    // leaves out; tst_bridge_client compares them with a new backend's.
    const BinaryBridgeCodec::DecodedSettings defaults;
    return {
        {QStringLiteral("fftSize"), defaults.fftSize},
        {QStringLiteral("spectrogramViewMode"), defaults.spectrogramViewMode},
        {QStringLiteral("spectrogramDisplayMode"), defaults.spectrogramDisplayMode},
        {QStringLiteral("viewerFullscreenMode"), defaults.viewerFullscreenMode},
        {QStringLiteral("dbRange"), static_cast<double>(defaults.dbRange)},
        {QStringLiteral("logScale"), defaults.logScale},
        {QStringLiteral("showFps"), defaults.showFps},
        {QStringLiteral("showLevelMeter"), defaults.showLevelMeter},
        {QStringLiteral("librarySortMode"), defaults.librarySortMode},
        {QStringLiteral("systemMediaControlsEnabled"), defaults.systemMediaControlsEnabled},
        {QStringLiteral("preventDisplaySleepInFullscreen"), defaults.preventDisplaySleepInFullscreen},
        {QStringLiteral("showFullscreenTitleStrip"), defaults.showFullscreenTitleStrip},
        {QStringLiteral("stretchShortTracks"), defaults.stretchShortTracks},
        {QStringLiteral("showSpectrogramCrosshair"), defaults.showSpectrogramCrosshair},
        {QStringLiteral("showSpectrogramScale"), defaults.showSpectrogramScale},
        {QStringLiteral("showFrequencyLegend"), defaults.showFrequencyLegend},
        {QStringLiteral("channelButtonsVisibility"), defaults.channelButtonsVisibility},
        {QStringLiteral("spectrogramZoomEnabled"), defaults.spectrogramZoomEnabled},
        {QStringLiteral("includeVideos"), defaults.includeVideos},
        {QStringLiteral("libraryWatchEnabled"), defaults.libraryWatchEnabled},
        {QStringLiteral("spectrogramFrequencyCap"), defaults.spectrogramFrequencyCap},
        {QStringLiteral("lastFmShowScrobbleProgress"), defaults.lastFmShowScrobbleProgress},
        {QStringLiteral("lastFmNowPlayingShortTracks"), defaults.lastFmNowPlayingShortTracks},
        {QStringLiteral("lastFmSendScrobblesAtPlayEnd"), defaults.lastFmSendScrobblesAtPlayEnd},
        {QStringLiteral("audioOutputId"), defaults.audioOutputId},
        {QStringLiteral("pauseOnOutputDisconnect"), defaults.pauseOnOutputDisconnect},
        {QStringLiteral("replayGainMode"), defaults.replayGainMode},
        {QStringLiteral("replayGainPreampDb"), double(defaults.replayGainPreampDb)},
        {QStringLiteral("replayGainUntaggedDb"), double(defaults.replayGainUntaggedDb)},
        {QStringLiteral("showReplayGainInStatusBar"), defaults.showReplayGainInStatusBar},
        // Not in the settings section: scrobbling starts off.
        {QStringLiteral("lastFmScrobblingEnabled"), false},
    };
}

void BridgeClient::setLogScale(bool value) {
    if (m_logScale != value) {
        m_logScale = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLogScale,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setRepeatMode(int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    if (m_repeatMode != clamped) {
        m_repeatMode = clamped;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetRepeatMode,
        static_cast<quint8>(clamped)));
}

void BridgeClient::setStopAfterCurrent(bool enabled) {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandStopAfterCurrent(m_currentPlaySerial, enabled));
}

void BridgeClient::setShuffleEnabled(bool value) {
    if (m_shuffleEnabled != value) {
        m_shuffleEnabled = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetShuffle,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setChannelPan(int channelIndex, int pan) {
    if (!m_currentTrackToken || channelIndex < 0 || channelIndex >= m_panChannels
        || pan < -100 || pan > 100) return;
    sendBinaryCommand(BinaryBridgeCodec::encodeChannelPan(
        m_currentTrackToken, static_cast<quint8>(channelIndex), static_cast<qint8>(pan)));
}

void BridgeClient::resetChannelPans() {
    if (m_currentTrackToken && m_panChannels) {
        sendBinaryCommand(BinaryBridgeCodec::encodeCommandU64(
            BinaryBridgeCodec::CmdResetChannelPans, m_currentTrackToken));
    }
}

void BridgeClient::setChannelLevel(int channelIndex, int attenuation) {
    if (!m_currentTrackToken || channelIndex < 0 || channelIndex >= 64
        || attenuation < 0 || attenuation > BinaryBridgeCodec::ChannelSilence) return;
    sendBinaryCommand(BinaryBridgeCodec::encodeChannelLevel(
        m_currentTrackToken, static_cast<quint8>(channelIndex), static_cast<quint8>(attenuation)));
}

void BridgeClient::resetChannelLevels() {
    if (m_currentTrackToken) {
        sendBinaryCommand(BinaryBridgeCodec::encodeCommandU64(
            BinaryBridgeCodec::CmdResetChannelLevels, m_currentTrackToken));
    }
}

void BridgeClient::toggleChannelMute(int channelIndex) {
    if (channelIndex < 0 || channelIndex > 63) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdToggleChannelMute,
        static_cast<quint8>(channelIndex)));
}

void BridgeClient::soloChannel(int channelIndex) {
    if (channelIndex < 0 || channelIndex > 63) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSoloChannel,
        static_cast<quint8>(channelIndex)));
}

void BridgeClient::setChannelButtonsVisibility(int value) {
    const int clamped = std::clamp(value, 0, 2);
    if (m_channelButtonsVisibility != clamped) {
        m_channelButtonsVisibility = clamped;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetChannelButtonsVisibility,
        static_cast<quint8>(clamped)));
}

bool BridgeClient::isChannelSilent(int channelIndex) const {
    if (channelIndex < 0 || channelIndex > 63) {
        return false;
    }
    const quint64 bit = 1ULL << channelIndex;
    return (m_mutedChannelsMask & bit) != 0
        || (m_soloedChannelsMask != 0 && (m_soloedChannelsMask & bit) == 0);
}

void BridgeClient::setShowLevelMeter(bool value) {
    if (m_showLevelMeter != value) {
        m_showLevelMeter = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetShowLevelMeter,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setShowFps(bool value) {
    if (m_showFps != value) {
        m_showFps = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetShowFps,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setShowSpectrogramCrosshair(bool value) {
    if (m_showSpectrogramCrosshair != value) {
        m_showSpectrogramCrosshair = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramCrosshair,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setShowSpectrogramScale(bool value) {
    if (m_showSpectrogramScale != value) {
        m_showSpectrogramScale = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramScale,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setShowFrequencyLegend(bool value) {
    if (m_showFrequencyLegend != value) {
        m_showFrequencyLegend = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetFrequencyLegend,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setSpectrogramZoomEnabled(bool value) {
    if (m_spectrogramZoomEnabled != value) {
        m_spectrogramZoomEnabled = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramZoomEnabled,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setSpectrogramFrequencyCap(bool value) {
    if (m_spectrogramFrequencyCap != value) {
        m_spectrogramFrequencyCap = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramFrequencyCap,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setSpectralPlot(quint32 tag) {
    if (tag == m_spectralPlot) {
        return;
    }
    const auto mode = tag & 255U;
    if (tag && ((mode != 2 && mode != 3) || tag >> 24 || ((tag >> 8) & 255U) == (tag >> 16))) {
        return;
    }
    if (!sendBinaryCommand(BinaryBridgeCodec::encodeCommandU32(BinaryBridgeCodec::CmdSetSpectralPlot, tag))) {
        return;
    }
    m_spectralPlot = tag;
    for (const auto &route : std::as_const(m_spectrogramRoutes)) {
        if (auto *item = qobject_cast<SpectrogramItem *>(route.item.data())) {
            item->setSpectralPlot(tag, spectrogramViewMode() == 1);
        }
    }
}

void BridgeClient::setSpectrogramZoomLevel(float level) {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandF32(
        BinaryBridgeCodec::CmdSetSpectrogramZoomLevel, level));
}

void BridgeClient::setSpectrogramViewAnchor(quint64 trackToken, double centerSeconds) {
    sendBinaryCommand(
        BinaryBridgeCodec::encodeCommandSpectrogramViewAnchor(trackToken, centerSeconds));
}

void BridgeClient::setSpectrogramWidgetWidth(int width) {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU32(
        BinaryBridgeCodec::CmdSetSpectrogramWidgetWidth,
        static_cast<quint32>(std::max(320, width))));
}

void BridgeClient::registerSpectrogramItem(QObject *item, int channelIndex) {
    if (item == nullptr || channelIndex < 0) {
        return;
    }
    m_spectrogramRoutes.removeIf([](const SpectrogramRoute &route) {
        return route.item.isNull();
    });
    for (SpectrogramRoute &route : m_spectrogramRoutes) {
        if (route.item == item) {
            route.channelIndex = channelIndex;
            return;
        }
    }
    m_spectrogramRoutes.push_back(SpectrogramRoute{
        .item = item,
        .channelIndex = channelIndex,
    });
    if (auto *view = qobject_cast<QQuickItem *>(item)) {
        auto &route = m_spectrogramRoutes.back();
        route.visibilityConnection = connect(view, &QQuickItem::visibleChanged, this, &BridgeClient::scheduleSpectrogramActivityUpdate);
        route.windowConnection = connect(view, &QQuickItem::windowChanged, this, [this](QQuickWindow *window) {
            observeSpectrogramWindow(window);
            scheduleSpectrogramActivityUpdate();
        });
        route.destructionConnection = connect(view, &QObject::destroyed, this, &BridgeClient::scheduleSpectrogramActivityUpdate);
        observeSpectrogramWindow(view->window());
    }
    if (auto *plot = qobject_cast<SpectrogramItem *>(item)) {
        plot->setSpectralPlot(m_spectralPlot);
    }
    observeSpectrogramFollow(item);
    scheduleSpectrogramActivityUpdate();
}

void BridgeClient::observeSpectrogramFollow(QObject *item) {
    auto *spectrogram = qobject_cast<SpectrogramItem *>(item);
    if (spectrogram == nullptr) {
        return;
    }
    observeSpectrogramFollowOf(spectrogram->viewFollow());
    connect(spectrogram, &SpectrogramItem::viewFollowChanged, this, [this, spectrogram]() {
        observeSpectrogramFollowOf(spectrogram->viewFollow());
    });
}

void BridgeClient::observeSpectrogramFollowOf(QObject *object) {
    auto *follow = qobject_cast<SpectrogramViewFollow *>(object);
    if (follow == nullptr || m_spectrogramFollows.contains(follow)) {
        return;
    }
    m_spectrogramFollows.insert(follow);
    connect(follow, &SpectrogramViewFollow::backendAnchorChanged,
        this, &BridgeClient::setSpectrogramViewAnchor);
    connect(follow, &QObject::destroyed, this, [this, follow]() {
        m_spectrogramFollows.remove(follow);
    });
}

void BridgeClient::unregisterSpectrogramItem(QObject *item) {
    if (item == nullptr) {
        return;
    }
    m_spectrogramRoutes.removeIf([item](const SpectrogramRoute &route) {
        if (!route.item.isNull() && route.item != item) return false;
        disconnect(route.visibilityConnection);
        disconnect(route.windowConnection);
        disconnect(route.destructionConnection);
        return true;
    });
    scheduleSpectrogramActivityUpdate();
}

void BridgeClient::observeSpectrogramWindow(QQuickWindow *window) {
    if (window == nullptr || m_spectrogramWindows.contains(window)) return;
    m_spectrogramWindows.insert(window);
    connect(WindowPresence::of(window), &WindowPresence::shownChanged,
            this, &BridgeClient::scheduleSpectrogramActivityUpdate);
    connect(window, &QObject::destroyed, this, [this, window]() {
        m_spectrogramWindows.remove(window);
        scheduleSpectrogramActivityUpdate();
    });
}

void BridgeClient::scheduleSpectrogramActivityUpdate() {
    if (m_spectrogramActivityPending) return;
    m_spectrogramActivityPending = true;
    QTimer::singleShot(0, this, &BridgeClient::updateSpectrogramActivity);
}

void BridgeClient::updateSpectrogramActivity() {
    m_spectrogramActivityPending = false;
    m_spectrogramRoutes.removeIf([](const SpectrogramRoute &route) { return route.item.isNull(); });
    // A brief unexposure keeps the window shown (see WindowPresence), so
    // it does not restart analysis.
    const bool active = std::any_of(m_spectrogramRoutes.cbegin(), m_spectrogramRoutes.cend(), [](const SpectrogramRoute &route) {
        const auto *view = qobject_cast<QQuickItem *>(route.item.data());
        QQuickWindow *window = view != nullptr ? view->window() : nullptr;
        return view != nullptr && view->isVisible() && window != nullptr
            && WindowPresence::of(window)->shown();
    });
    if (active == m_spectrogramActive) return;
    m_spectrogramActive = active;
    const bool sent = sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSpectrogramActive, active ? 1 : 0));
    // No pane is shown while analysis is off, and showing one starts a
    // fresh session, which clears the columns anyway: they are released
    // until then. A pane hidden while another keeps analysis on keeps them,
    // so that turning analysis on again restarts nothing for the panes on
    // screen.
    bool released = false;
    for (const SpectrogramRoute &route : std::as_const(m_spectrogramRoutes)) {
        auto *pane = qobject_cast<SpectrogramItem *>(route.item.data());
        if (pane == nullptr) {
            continue;
        }
        if (active) {
            pane->retainStorage();
        } else {
            pane->releaseStorage();
            released = true;
        }
    }
    if (!active && sent) {
        ++m_spectrogramStopsSent;
        if (released) {
            m_spectrogramStaleGate = true;
            m_spectrogramStopKnown = false;
        }
    }
}

bool BridgeClient::readSpectrogramStops(quint64 &count, quint64 &generation) const {
    if (m_spectrogramStopsOverride) {
        return m_spectrogramStopsOverride(count, generation);
    }
    if (m_ffiBridge == nullptr) {
        return false;
    }
    std::uint64_t stops = 0;
    std::uint64_t stopGeneration = 0;
    if (!ferrous_ffi_bridge_spectrogram_stops(m_ffiBridge, &stops, &stopGeneration)) {
        return false;
    }
    count = stops;
    generation = stopGeneration;
    return true;
}

bool BridgeClient::staleSpectrogramFrame(quint64 generation) {
    if (!m_spectrogramStopKnown) {
        quint64 count = 0;
        quint64 stopGeneration = 0;
        if (!readSpectrogramStops(count, stopGeneration)) {
            // Without a bridge nothing tells: take what comes.
            m_spectrogramStaleGate = false;
            return false;
        }
        if (count < m_spectrogramStopsSent) {
            // Analysis has not turned off yet: this is from before.
            return true;
        }
        m_spectrogramStopKnown = true;
        m_spectrogramStopGeneration = stopGeneration;
    }
    // No session starts while analysis is off; the first newer one is the
    // session showing a view started, and all after it are newer still.
    if (generation > m_spectrogramStopGeneration) {
        m_spectrogramStaleGate = false;
        return false;
    }
    return true;
}

void BridgeClient::setSystemMediaControlsEnabled(bool value) {
    if (m_systemMediaControlsEnabled != value) {
        m_systemMediaControlsEnabled = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetSystemMediaControls,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setIncludeVideos(bool value) {
    if (m_includeVideos == value) return;
    m_includeVideos = value;
    scheduleSnapshotChanged();
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(BinaryBridgeCodec::CmdSetIncludeVideos, value));
}

void BridgeClient::selectAudioTrack(int number) {
    if (number < 1 || number > m_audioTracks.size()) return;
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandSelectAudioTrack(
        m_currentTrackToken, static_cast<quint32>(number)));
}

void BridgeClient::setLibraryWatchEnabled(bool value) {
    if (m_libraryWatchEnabled != value) {
        m_libraryWatchEnabled = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLibraryWatchEnabled,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setQueueColumnWidth(const QString &column, int width) {
    if (width != 0
        && (width < BinaryBridgeCodec::kMinQueueColumnWidth
            || width > BinaryBridgeCodec::kMaxQueueColumnWidth)) {
        return;
    }
    BinaryBridgeCodec::QueueColumnWidths widths = m_queueColumnWidths;
    quint16 *target = nullptr;
    if (column == QStringLiteral("artist")) {
        target = &widths.artist;
    } else if (column == QStringLiteral("album")) {
        target = &widths.album;
    } else if (column == QStringLiteral("length")) {
        target = &widths.length;
    }
    if (target == nullptr || *target == static_cast<quint16>(width)) {
        return;
    }
    *target = static_cast<quint16>(width);
    m_queueColumnWidths = widths;
    emit queueColumnWidthsChanged();
    // Every column, so a request that overtakes an earlier one keeps it.
    sendBinaryCommand(
        BinaryBridgeCodec::encodeCommandQueueColumnWidths(widths, ++m_queueColumnWidthsGeneration));
}

// Take the column widths the backend sent once it has taken the latest ones
// sent to it: a snapshot it built before then has earlier widths, which
// must not replace newer ones the UI is still waiting for. Once it has, it
// sends what it keeps, which may also be a change of its own, as when it
// reads the settings again.
void BridgeClient::applyBackendQueueColumnWidths(
    const BinaryBridgeCodec::QueueColumnWidths &sent, quint32 generation) {
    if (generation != m_queueColumnWidthsGeneration) {
        return;
    }
    const auto checked = [](quint16 width) -> quint16 {
        return width >= BinaryBridgeCodec::kMinQueueColumnWidth
                && width <= BinaryBridgeCodec::kMaxQueueColumnWidth
            ? width
            : 0;
    };
    const BinaryBridgeCodec::QueueColumnWidths widths{
        checked(sent.artist), checked(sent.album), checked(sent.length)};
    if (m_queueColumnWidths != widths) {
        m_queueColumnWidths = widths;
        emit queueColumnWidthsChanged();
    }
}

bool BridgeClient::setKeyboardShortcuts(const QVariantMap &shortcuts) {
    BinaryBridgeCodec::KeyboardShortcuts next;
    for (auto it = shortcuts.cbegin(); it != shortcuts.cend(); ++it) {
        if (!it.value().canConvert<QString>()) {
            return false;
        }
        next.insert(it.key(), it.value().toString());
    }
    if (next == m_keyboardShortcuts) {
        return true;
    }
    // The whole set, so a request that overtakes an earlier one keeps it.
    const quint32 generation = m_keyboardShortcutsGeneration + 1;
    const QByteArray command = BinaryBridgeCodec::encodeCommandKeyboardShortcuts(next, generation);
    // Empty for shortcuts out of the backend's bounds, which are not an
    // oversized command to report.
    if (command.isEmpty() || !sendBinaryCommand(command)) {
        return false;
    }
    m_keyboardShortcutsGeneration = generation;
    m_keyboardShortcuts = next;
    emit keyboardShortcutsChanged();
    return true;
}

// Take the shortcuts the backend sent once it has taken the latest ones sent
// to it, as applyBackendQueueColumnWidths does the column widths: a snapshot
// it built before then must not replace a newer edit.
void BridgeClient::applyBackendKeyboardShortcuts(
    const BinaryBridgeCodec::KeyboardShortcuts &shortcuts, quint32 generation) {
    if (generation != m_keyboardShortcutsGeneration || m_keyboardShortcuts == shortcuts) {
        return;
    }
    m_keyboardShortcuts = shortcuts;
    emit keyboardShortcutsChanged();
}

QRect BridgeClient::fitWindowToScreens(
    const QRect &saved, const QList<QRect> &screens, const QSize &minimum) {
    if (screens.isEmpty() || saved.isEmpty()) {
        return saved;
    }
    QRect screen = screens.constFirst();
    qint64 largestOverlap = 0;
    for (const QRect &candidate : screens) {
        const QRect overlap = candidate.intersected(saved);
        const qint64 area = static_cast<qint64>(overlap.width()) * overlap.height();
        if (area > largestOverlap) {
            largestOverlap = area;
            screen = candidate;
        }
    }
    const int width = std::min(std::max(saved.width(), minimum.width()), screen.width());
    const int height = std::min(std::max(saved.height(), minimum.height()), screen.height());
    QRect fitted(saved.topLeft(), QSize(width, height));
    if (largestOverlap == 0) {
        fitted.moveCenter(screen.center());
        return fitted;
    }
    fitted.moveLeft(std::clamp(fitted.left(), screen.left(), screen.right() - width + 1));
    fitted.moveTop(std::clamp(fitted.top(), screen.top(), screen.bottom() - height + 1));
    return fitted;
}

bool BridgeClient::hasSavedWindowLayout() const {
    return m_hasSavedWindowLayout;
}

QVariantMap BridgeClient::savedWindowLayout() const {
    return m_savedWindowLayout;
}

QVariantMap BridgeClient::windowLayoutMap(
    const BinaryBridgeCodec::WindowLayout &saved, const QList<QRect> &screens) {
    QVariantMap layout;
    if (saved.hasGeometry) {
        // The backend keeps extents below 65536, so they fit an int.
        const QRect fitted = fitWindowToScreens(
            QRect(saved.x, saved.y, static_cast<int>(saved.width), static_cast<int>(saved.height)),
            screens,
            // The window keeps to its own minimum size.
            QSize());
        layout.insert(QStringLiteral("x"), fitted.x());
        layout.insert(QStringLiteral("y"), fitted.y());
        layout.insert(QStringLiteral("width"), fitted.width());
        layout.insert(QStringLiteral("height"), fitted.height());
    }
    layout.insert(QStringLiteral("maximized"), saved.maximized);
    if (std::isfinite(saved.sidebarWidthRatio) && saved.sidebarWidthRatio >= 0.0F) {
        layout.insert(QStringLiteral("sidebarWidthRatio"), static_cast<double>(saved.sidebarWidthRatio));
    }
    if (std::isfinite(saved.queueHeightRatio) && saved.queueHeightRatio >= 0.0F) {
        layout.insert(QStringLiteral("queueHeightRatio"), static_cast<double>(saved.queueHeightRatio));
    }
    layout.insert(QStringLiteral("visualizationMode"), std::min<int>(saved.visualizationMode, 3));
    layout.insert(QStringLiteral("followCurrentTrack"), saved.followCurrentTrack);
    layout.insert(QStringLiteral("panesLocked"), saved.panesLocked);
    return layout;
}

void BridgeClient::setWindowLayout(const QVariantMap &layout) {
    BinaryBridgeCodec::WindowLayout command;
    const auto number = [&layout](const QString &key, double *value) {
        bool ok = false;
        *value = layout.value(key).toDouble(&ok);
        return ok && std::isfinite(*value);
    };
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    if (number(QStringLiteral("x"), &x) && number(QStringLiteral("y"), &y)
        && number(QStringLiteral("width"), &width) && number(QStringLiteral("height"), &height)
        && width >= 1.0 && height >= 1.0 && width < 65536.0 && height < 65536.0
        && std::abs(x) < 1e6 && std::abs(y) < 1e6) {
        command.hasGeometry = true;
        command.x = static_cast<qint32>(std::lround(x));
        command.y = static_cast<qint32>(std::lround(y));
        command.width = static_cast<quint32>(std::lround(width));
        command.height = static_cast<quint32>(std::lround(height));
    }
    command.maximized = layout.value(QStringLiteral("maximized")).toBool();
    double ratio = 0.0;
    if (number(QStringLiteral("sidebarWidthRatio"), &ratio) && ratio >= 0.0) {
        command.sidebarWidthRatio = static_cast<float>(ratio);
    }
    if (number(QStringLiteral("queueHeightRatio"), &ratio) && ratio >= 0.0) {
        command.queueHeightRatio = static_cast<float>(ratio);
    }
    command.visualizationMode = static_cast<quint8>(
        std::clamp(layout.value(QStringLiteral("visualizationMode")).toInt(), 0, 3));
    command.followCurrentTrack =
        layout.value(QStringLiteral("followCurrentTrack"), true).toBool();
    command.panesLocked = layout.value(QStringLiteral("panesLocked")).toBool();
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandWindowLayout(command));
}

void BridgeClient::setLastFmScrobblingEnabled(bool value) {
    if (m_lastFmScrobblingEnabled != value) {
        m_lastFmScrobblingEnabled = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLastFmScrobblingEnabled,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::beginLastFmAuth() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(
        BinaryBridgeCodec::CmdBeginLastFmAuth));
}

void BridgeClient::completeLastFmAuth() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(
        BinaryBridgeCodec::CmdCompleteLastFmAuth));
}

void BridgeClient::disconnectLastFm() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(
        BinaryBridgeCodec::CmdDisconnectLastFm));
}

void BridgeClient::setLastFmScrobblingPaused(bool value) {
    if (m_lastFmScrobblingPaused != value) {
        m_lastFmScrobblingPaused = value;
        scheduleLastFmScrobbleChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLastFmScrobblingPaused,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setLastFmShowScrobbleProgress(bool value) {
    if (m_lastFmShowScrobbleProgress != value) {
        m_lastFmShowScrobbleProgress = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLastFmShowScrobbleProgress,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setLastFmNowPlayingShortTracks(bool value) {
    if (m_lastFmNowPlayingShortTracks != value) {
        m_lastFmNowPlayingShortTracks = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLastFmNowPlayingShortTracks,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::setLastFmSendScrobblesAtPlayEnd(bool value) {
    if (m_lastFmSendScrobblesAtPlayEnd != value) {
        m_lastFmSendScrobblesAtPlayEnd = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetLastFmSendScrobblesAtPlayEnd,
        static_cast<quint8>(value ? 1 : 0)));
}

namespace {

// A ReplayGain gain the settings offer: in their range, in 0.5 dB steps.
double replayGainSettingDb(double db) {
    if (!std::isfinite(db)) {
        return 0.0;
    }
    return std::clamp(std::round(db * 2.0) / 2.0, double(BinaryBridgeCodec::kMinReplayGainDb),
        double(BinaryBridgeCodec::kMaxReplayGainDb));
}

} // namespace

void BridgeClient::setAudioOutput(const QString &id, const QString &name, bool pause) {
    if (sendBinaryCommand(BinaryBridgeCodec::encodeCommandAudioOutput(id, name, pause))) {
        m_audioOutputId = id;
        m_audioOutputName = name;
        m_pauseOnOutputDisconnect = pause;
        scheduleSnapshotChanged();
    }
}

void BridgeClient::sendReplayGain() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandReplayGain(
        static_cast<quint8>(m_replayGainMode), static_cast<float>(m_replayGainPreampDb),
        static_cast<float>(m_replayGainUntaggedDb)));
}

void BridgeClient::setReplayGainMode(int mode) {
    const int clamped = std::clamp(mode, int(BinaryBridgeCodec::ReplayGainOff),
        int(BinaryBridgeCodec::ReplayGainAuto));
    if (m_replayGainMode != clamped) {
        m_replayGainMode = clamped;
        scheduleSnapshotChanged();
    }
    sendReplayGain();
}

void BridgeClient::setReplayGainPreampDb(double db) {
    const double value = replayGainSettingDb(db);
    if (m_replayGainPreampDb != value) {
        m_replayGainPreampDb = value;
        scheduleSnapshotChanged();
    }
    sendReplayGain();
}

void BridgeClient::setReplayGainUntaggedDb(double db) {
    const double value = replayGainSettingDb(db);
    if (m_replayGainUntaggedDb != value) {
        m_replayGainUntaggedDb = value;
        scheduleSnapshotChanged();
    }
    sendReplayGain();
}

void BridgeClient::setShowReplayGainInStatusBar(bool value) {
    if (m_showReplayGainInStatusBar != value) {
        m_showReplayGainInStatusBar = value;
        scheduleSnapshotChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU8(
        BinaryBridgeCodec::CmdSetShowReplayGainInStatusBar,
        static_cast<quint8>(value ? 1 : 0)));
}

void BridgeClient::playAt(int index) {
    if (index < 0) {
        return;
    }
    // The clock goes on with the current track until the engine reports
    // the switch.
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=play_at index=%1 state=%2 current_path=%3 playing_index=%4 selected_index=%5")
                .arg(index)
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandQueueRow(
        BinaryBridgeCodec::CmdPlayAt,
        m_queueRevision,
        static_cast<quint32>(index)));
}

void BridgeClient::jumpToQueueRow(int index) {
    if (index < 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandQueueRow(
        BinaryBridgeCodec::CmdJumpTo,
        m_queueRevision,
        static_cast<quint32>(index)));
}

void BridgeClient::saveQueueAsPlaylist(const QUrl &destination) {
    if (savingPlaylist()) {
        return;
    }
    const QString path = destination.toLocalFile();
    const QString suffix = QStringLiteral(".m3u8");
    if (path.isEmpty() || !destination.host().isEmpty() || destination.fileName().size() <= suffix.size()
        || !path.endsWith(suffix, Qt::CaseInsensitive)) {
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18nc("@info", "Choose a local file with the .m3u8 extension to save the playlist."));
        return;
    }
    if (sendBinaryCommand(BinaryBridgeCodec::encodeCommandSaveQueueAsPlaylist(m_queueRevision, path))) {
        m_playlistDestination = path;
        emit savingPlaylistChanged();
    }
}

void BridgeClient::setQueueSearchQuery(const QString &query) {
    const QString nextQuery = canonicalizeSearchQuery(query);
    if (nextQuery == m_queueSearchQuery) {
        return;
    }
    m_queueSearchQuery = nextQuery;
    m_queueSearchRefreshTimer.stop();
    // Results on their way are of the query before: none is taken until
    // this one is sent and answered.
    m_queueSearchSeq += 1;
    if (nextQuery.isEmpty()) {
        m_queueSearchDebounceTimer.stop();
        m_queueSearchModel.clear();
        setQueueSearchResultsQuery(QString());
        setQueueSearchBusy(false);
        // Results still on their way are of no query now, and the backend
        // lets its copy of the queue go.
        flushQueueSearchQuery();
        return;
    }
    // As global search's pause: longer for a first character, which finds
    // the most rows.
    m_queueSearchDebounceTimer.setInterval(nextQuery.size() <= m_globalSearchShortDebounceChars
                                               ? m_globalSearchShortDebounceMs
                                               : m_globalSearchDebounceMs);
    m_queueSearchDebounceTimer.start();
    setQueueSearchBusy(true);
}

QObject *BridgeClient::queueSearchModel() const {
    return const_cast<QueueSearchResultsModel *>(&m_queueSearchModel);
}

void BridgeClient::setQueueSearchBusy(bool busy) {
    if (m_queueSearchBusy == busy) {
        return;
    }
    m_queueSearchBusy = busy;
    emit queueSearchChanged();
}

void BridgeClient::setQueueSearchResultsQuery(const QString &query) {
    if (m_queueSearchResultsQuery == query) {
        return;
    }
    m_queueSearchResultsQuery = query;
    emit queueSearchChanged();
}

void BridgeClient::flushQueueSearchQuery() {
    m_queueSearchDebounceTimer.stop();
    m_queueSearchRefreshTimer.stop();
    m_queueSearchSeq += 1;
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandQueueSearch(m_queueSearchSeq, m_queueSearchQuery));
}

void BridgeClient::refreshQueueSearch() {
    // A query still waiting for its pause is sent for the new rows anyway.
    if (!m_queueSearchQuery.isEmpty() && !m_queueSearchDebounceTimer.isActive()) {
        m_queueSearchRefreshTimer.start();
    }
}

void BridgeClient::applyQueueSearchResults(const BinaryBridgeCodec::DecodedQueueSearch &results) {
    // Results of an older query, or of rows the client does not have: a
    // newer search is sent, or is sent once the client's rows change.
    if (results.seq != m_queueSearchSeq || m_queueSearchQuery.isEmpty()
        || results.revision != m_queueRevision || m_queueRevision == 0) {
        return;
    }
    m_queueSearchModel.setRows(results.rows, results.bestRow);
    setQueueSearchResultsQuery(m_queueSearchQuery);
    setQueueSearchBusy(false);
}

void BridgeClient::selectQueueIndex(int index) {
    // -1 clears the selection, in the backend too, so that a row inserted
    // above does not bring back the row that was selected.
    index = std::max(index, -1);
    if (m_selectedQueueIndex == index) {
        return;
    }
    m_selectedQueueIndex = index;
    scheduleSnapshotChanged();
    const quint64 serial = m_queueSelectionsSent + 1;
    if (sendBinaryCommand(BinaryBridgeCodec::encodeCommandSelectQueue(
            m_queueRevision,
            serial,
            static_cast<qint32>(index)))) {
        m_queueSelectionsSent = serial;
    }
}

void BridgeClient::removeIndices(const QVariantList &indices) {
    QSet<quint32> unique;
    for (const QVariant &value : indices) {
        bool ok = false;
        const int index = value.toInt(&ok);
        if (ok && index >= 0 && index < m_queueLength) unique.insert(static_cast<quint32>(index));
    }
    QList<quint32> sorted = unique.values();
    std::sort(sorted.begin(), sorted.end(), std::greater<quint32>());
    // Every batch names rows at the same revision; the backend carries the
    // later batches across the removals of the earlier ones.
    for (qsizetype start = 0; start < sorted.size(); start += 4096) {
        sendBinaryCommand(BinaryBridgeCodec::encodeCommandRemoveMany(
            m_queueRevision, sorted.mid(start, 4096)));
    }
}

void BridgeClient::removeAt(int index) {
    if (index < 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandQueueRow(
        BinaryBridgeCodec::CmdRemoveAt,
        m_queueRevision,
        static_cast<quint32>(index)));
}

void BridgeClient::moveQueue(int from, int to) {
    if (from < 0 || to < 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandMoveQueue(
        m_queueRevision,
        static_cast<quint32>(from),
        static_cast<quint32>(to)));
}

QList<quint32> BridgeClient::queueRowList(const QVariantList &rows) const {
    QSet<quint32> unique;
    for (const QVariant &value : rows) {
        bool ok = false;
        const int row = value.toInt(&ok);
        if (ok && row >= 0 && row < m_queueLength) {
            unique.insert(static_cast<quint32>(row));
        }
    }
    QList<quint32> sorted = unique.values();
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

void BridgeClient::moveQueueRows(const QVariantList &rows, int before) {
    const QList<quint32> sorted = queueRowList(rows);
    if (sorted.isEmpty() || before < 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandMoveQueueRows(
        m_queueRevision,
        BinaryBridgeCodec::QueueRowsMoveBefore,
        static_cast<quint32>(std::min(before, m_queueLength)),
        sorted));
}

void BridgeClient::shiftQueueRows(const QVariantList &rows, int direction) {
    const QList<quint32> sorted = queueRowList(rows);
    if (sorted.isEmpty() || direction == 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandMoveQueueRows(
        m_queueRevision,
        direction < 0 ? BinaryBridgeCodec::QueueRowsMoveUp : BinaryBridgeCodec::QueueRowsMoveDown,
        0,
        sorted));
}

void BridgeClient::clearQueue() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdClearQueue));
}

void BridgeClient::togglePlayNext(const QVariantList &rows) {
    const QList<quint32> sorted = queueRowList(rows);
    if (sorted.isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandTogglePlayNext(m_queueRevision, sorted));
}

void BridgeClient::clearPlayNext() {
    if (m_queueRowsModel.playNextCount() == 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdClearPlayNext));
}

int BridgeClient::playNextCount() const {
    return m_queueRowsModel.playNextCount();
}

int BridgeClient::playNextPlace(int row) const {
    return m_queueRowsModel.playNextPlace(row);
}

bool BridgeClient::allPlayNext(const QVariantList &rows) const {
    const QList<quint32> sorted = queueRowList(rows);
    return !sorted.isEmpty() && std::all_of(sorted.cbegin(), sorted.cend(), [this](quint32 row) {
        return m_queueRowsModel.playNextPlace(static_cast<int>(row)) > 0;
    });
}

void BridgeClient::undoQueueChange() {
    if (m_queueUndoId == 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU64(
        BinaryBridgeCodec::CmdUndoQueueChange, m_queueUndoId));
}

void BridgeClient::redoQueueChange() {
    if (m_queueRedoId == 0) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandU64(
        BinaryBridgeCodec::CmdRedoQueueChange, m_queueRedoId));
}

void BridgeClient::replaceAlbumAt(int index) {
    if (index < 0 || index >= m_libraryAlbumTrackPaths.size()) {
        return;
    }
    replaceWithPaths(m_libraryAlbumTrackPaths[index]);
}

void BridgeClient::appendAlbumAt(int index) {
    if (index < 0 || index >= m_libraryAlbumTrackPaths.size()) {
        return;
    }
    appendPaths(m_libraryAlbumTrackPaths[index]);
}

void BridgeClient::playTrack(const QString &path) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("ui-prof"),
            QStringLiteral(
                "playback_command action=play_track target_path=%1 state=%2 current_path=%3 playing_index=%4 selected_index=%5")
                .arg(playbackLogPathField(normalized))
                .arg(m_playbackState)
                .arg(playbackLogPathField(m_currentTrackPath))
                .arg(m_playingQueueIndex)
                .arg(m_selectedQueueIndex));
    }
#endif
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdPlayTrack,
        normalized));
}

void BridgeClient::appendTrack(const QString &path) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdAddTrack,
        normalized));
}

void BridgeClient::replaceAlbumByKey(const QString &artist, const QString &album) {
    if (artist.trimmed().isEmpty() || album.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandStringPair(
        BinaryBridgeCodec::CmdReplaceAlbumByKey,
        artist,
        album));
}

void BridgeClient::appendAlbumByKey(const QString &artist, const QString &album) {
    if (artist.trimmed().isEmpty() || album.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandStringPair(
        BinaryBridgeCodec::CmdAppendAlbumByKey,
        artist,
        album));
}

void BridgeClient::replaceArtistByName(const QString &artist) {
    if (artist.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdReplaceArtistByKey,
        artist));
}

void BridgeClient::appendArtistByName(const QString &artist) {
    if (artist.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdAppendArtistByKey,
        artist));
}

void BridgeClient::replaceRootByPath(const QString &rootPath) {
    if (rootPath.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdReplaceRootByPath,
        rootPath));
}

void BridgeClient::appendRootByPath(const QString &rootPath) {
    if (rootPath.trimmed().isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdAppendRootByPath,
        rootPath));
}

void BridgeClient::replaceAllLibraryTracks() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(
        BinaryBridgeCodec::CmdReplaceAllTracks));
}

void BridgeClient::appendAllLibraryTracks() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(
        BinaryBridgeCodec::CmdAppendAllTracks));
}

void BridgeClient::replaceWithPaths(const QStringList &paths) {
    sendPathListCommand(
        BinaryBridgeCodec::CmdReplaceAlbum,
        paths,
        ki18ncp("@info",
                "Couldn't open %1 file at once: the list is over the %2 MiB the "
                "backend takes in one command. The queue was not changed.",
                "Couldn't open %1 files at once: the list is over the %2 MiB the "
                "backend takes in one command. The queue was not changed."));
}

void BridgeClient::appendPaths(const QStringList &paths) {
    sendPathListCommand(
        BinaryBridgeCodec::CmdAppendAlbum,
        paths,
        ki18ncp("@info",
                "Couldn't add %1 file at once: the list is over the %2 MiB the "
                "backend takes in one command. The queue was not changed.",
                "Couldn't add %1 files at once: the list is over the %2 MiB the "
                "backend takes in one command. The queue was not changed."));
}

void BridgeClient::insertPaths(const QStringList &paths, int row) {
    BinaryBridgeCodec::LibraryQueueItem item;
    item.paths.reserve(paths.size());
    for (const QString &path : paths) {
        const QString normalized = normalizeLocalPathArg(path);
        if (!normalized.isEmpty()) {
            item.paths.push_back(normalized);
        }
    }
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementInsert, {item}, row);
}

void BridgeClient::playLibraryItems(const QVariant &items) {
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementReplace,
                     items.value<BinaryBridgeCodec::LibraryQueueItems>(), -1);
}

void BridgeClient::appendLibraryItems(const QVariant &items) {
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementAppend,
                     items.value<BinaryBridgeCodec::LibraryQueueItems>(), -1);
}

void BridgeClient::playNextLibraryItems(const QVariant &items) {
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementPlayNext,
                     items.value<BinaryBridgeCodec::LibraryQueueItems>(), -1);
}

void BridgeClient::playNextTrack(const QString &path) {
    BinaryBridgeCodec::LibraryQueueItem item;
    const QString normalized = normalizeLocalPathArg(path);
    if (!normalized.isEmpty()) {
        item.paths = {normalized};
    }
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementPlayNext, {item}, -1);
}

void BridgeClient::playNextAlbumByKey(const QString &artist, const QString &album) {
    if (artist.trimmed().isEmpty() || album.trimmed().isEmpty()) {
        return;
    }
    BinaryBridgeCodec::LibraryQueueItem item;
    item.kind = BinaryBridgeCodec::LibraryQueueItem::Album;
    item.value = artist;
    item.album = album;
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementPlayNext, {item}, -1);
}

void BridgeClient::playNextArtistByName(const QString &artist) {
    BinaryBridgeCodec::LibraryQueueItem item;
    item.kind = BinaryBridgeCodec::LibraryQueueItem::Artist;
    item.value = artist;
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementPlayNext, {item}, -1);
}

void BridgeClient::insertLibraryItems(const QVariant &items, int row) {
    sendLibraryItems(BinaryBridgeCodec::QueuePlacementInsert,
                     items.value<BinaryBridgeCodec::LibraryQueueItems>(), row);
}

void BridgeClient::sendLibraryItems(
    BinaryBridgeCodec::QueuePlacement placement,
    BinaryBridgeCodec::LibraryQueueItems items,
    int row) {
    // The library model's rows hold local paths already.
    qsizetype trackCount = 0;
    items.removeIf([&trackCount](const BinaryBridgeCodec::LibraryQueueItem &item) {
        if (item.kind == BinaryBridgeCodec::LibraryQueueItem::Paths) {
            trackCount += item.paths.size();
            return item.paths.isEmpty();
        }
        return item.value.trimmed().isEmpty();
    });
    if (items.isEmpty()) {
        return;
    }
    if (placement == BinaryBridgeCodec::QueuePlacementInsert && (row < 0 || row >= m_queueLength)) {
        // After the last row is where an append goes.
        placement = BinaryBridgeCodec::QueuePlacementAppend;
    }
    // One command keeps the rows a single queue change, so they are never
    // split; rows over the bound are refused whole.
    const QByteArray command = BinaryBridgeCodec::encodeCommandQueueLibraryItems(
        placement,
        m_queueRevision,
        placement == BinaryBridgeCodec::QueuePlacementInsert ? static_cast<quint32>(row) : 0U,
        items);
    if (command.isEmpty()) {
        logDiagnostic(
            QStringLiteral("bridge"),
            QStringLiteral("refuse library rows command rows=%1 paths=%2: over the command bound")
                .arg(items.size())
                .arg(trackCount));
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18ncp("@info",
                           "Couldn't queue %1 library row at once: it is over the %2 "
                           "MiB the backend takes in one command. The queue was not "
                           "changed.",
                           "Couldn't queue %1 library rows at once: they are over the %2 "
                           "MiB the backend takes in one command. The queue was not "
                           "changed.",
                           items.size(),
                           BinaryBridgeCodec::kMaxCommandPayloadBytes / (1024 * 1024)));
        return;
    }
    sendBinaryCommand(command);
}

void BridgeClient::sendPathListCommand(
    quint16 cmdId,
    const QStringList &paths,
    const KLocalizedString &tooLargeMessage) {
    QStringList sanitized;
    sanitized.reserve(paths.size());
    for (const QString &path : paths) {
        const QString normalized = normalizeLocalPathArg(path);
        if (!normalized.isEmpty()) {
            sanitized.push_back(normalized);
        }
    }
    if (sanitized.isEmpty()) {
        return;
    }
    // One command keeps a replacement a single queue change, so the list is
    // never split; one over the bound is refused whole.
    const QByteArray command = BinaryBridgeCodec::encodeCommandStringList(cmdId, sanitized);
    if (command.isEmpty()) {
        logDiagnostic(
            QStringLiteral("bridge"),
            QStringLiteral("refuse path list command id=%1 paths=%2: over the command bound")
                .arg(cmdId)
                .arg(sanitized.size()));
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    tooLargeMessage.subs(sanitized.size())
                        .subs(BinaryBridgeCodec::kMaxCommandPayloadBytes / (1024 * 1024))
                        .toString());
        return;
    }
    sendBinaryCommand(command);
}

QString BridgeClient::libraryAlbumCoverAt(int index) const {
    if (index < 0 || index >= m_libraryAlbumCoverPaths.size()) {
        return {};
    }
    const QString path = m_libraryAlbumCoverPaths[index];
    if (path.isEmpty()) {
        return {};
    }
    return QUrl::fromLocalFile(path).toString();
}

QString BridgeClient::libraryThumbnailSource(const QString &path, const QString &stamp) const {
    const QString normalizedPath = normalizeLocalPathArg(path);
    if (normalizedPath.isEmpty()) {
        return {};
    }

    // The stamp changes when the image is replaced at the same path, and Qt
    // caches images by URL, so a new stamp makes a new URL that loads it.
    const QString cacheKey = stamp + QLatin1Char('|') + normalizedPath;
    if (const auto it = m_libraryThumbnailSourceCache.constFind(cacheKey);
        it != m_libraryThumbnailSourceCache.constEnd()) {
        return it.value();
    }

    QString result = cacheOnlyLocalFileUrl(normalizedPath);
    if (!result.isEmpty() && !stamp.isEmpty() && stamp != QStringLiteral("0")) {
        result += QStringLiteral("#v=") + stamp;
    }
    m_libraryThumbnailSourceCache.insert(cacheKey, result);
    if (m_libraryThumbnailSourceCache.size() > 4096) {
        m_libraryThumbnailSourceCache.clear();
        m_libraryThumbnailSourceCache.insert(cacheKey, result);
    }
    return result;
}

QString BridgeClient::queuePathAt(int index) const {
    const QueueRowData *row = m_queueRowsModel.rowAt(index);
    return row != nullptr ? row->path : QString{};
}

bool BridgeClient::queueContainsPath(const QString &path) const {
    return m_queueRowsModel.containsPath(path);
}

int BridgeClient::queueIndexOfPath(const QString &path) const {
    if (path.isEmpty() || !m_queueRowsModel.containsPath(path)) {
        return -1;
    }
    const int count = m_queueRowsModel.rowCount();
    for (int index = 0; index < count; ++index) {
        const QueueRowData *row = m_queueRowsModel.rowAt(index);
        if (row != nullptr && row->path == path) {
            return index;
        }
    }
    return -1;
}

bool BridgeClient::applyQueueRows(const BinaryBridgeCodec::DecodedQueue &queue,
                                  PreparedQueueRows *prepared) {
    const bool usePrepared = prepared != nullptr && prepared->prepared;
    if (queue.kind == BinaryBridgeCodec::QueueFull) {
        m_queueRowsModel.setRows(usePrepared ? std::move(prepared->rows)
                                             : queueRowsFromTracks(queue.tracks));
        return m_queueRowsModel.rowCount() == queue.len;
    }
    if (usePrepared && prepared->opRows.size() != queue.ops.size()) {
        return false;
    }
    // The rows of operation `i`.
    const auto opRows = [&](qsizetype i) {
        return usePrepared ? std::move(prepared->opRows[i])
                           : queueRowsFromTracks(queue.ops.at(i).tracks);
    };
    // Only the rows the operations name change, each with its row signals,
    // so views keep their place and selections follow their rows.
    for (qsizetype i = 0; i < queue.ops.size(); ++i) {
        const BinaryBridgeCodec::DecodedQueueOp &op = queue.ops.at(i);
        bool applied = false;
        switch (op.type) {
        case BinaryBridgeCodec::QueueOpInsert:
            applied = m_queueRowsModel.insertRowsAt(op.index, opRows(i));
            break;
        case BinaryBridgeCodec::QueueOpRemove:
            applied = m_queueRowsModel.removeRowsAt(op.index, op.count);
            break;
        case BinaryBridgeCodec::QueueOpMove:
            applied = m_queueRowsModel.moveRow(op.index, op.to);
            break;
        case BinaryBridgeCodec::QueueOpMoveRows:
            applied = m_queueRowsModel.moveRows(op.index, op.count, op.to);
            break;
        case BinaryBridgeCodec::QueueOpUpdate: {
            QVector<QueueRowData> rows = opRows(i);
            applied = rows.size() == 1
                && m_queueRowsModel.updateRow(op.index, std::move(rows.first()));
            break;
        }
        default:
            break;
        }
        if (!applied) {
            return false;
        }
    }
    return m_queueRowsModel.rowCount() == queue.len;
}

void BridgeClient::requestQueueResync() {
    if (m_queueResyncRequested) {
        return;
    }
    m_queueResyncRequested = true;
    logDiagnostic(
        QStringLiteral("bridge"),
        QStringLiteral("queue rows at revision %1 cannot take the backend's update; "
                       "asking for the whole queue")
            .arg(m_queueRevision));
    requestSnapshot();
}

QVariant BridgeClient::queueTrackNumberAt(int index) const {
    return m_queueRowsModel.trackNumberAt(index);
}

void BridgeClient::addLibraryRoot(const QString &path, const QString &name) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    m_pendingAddRootPath = normalized;
    m_pendingAddRootIssuedMs = QDateTime::currentMSecsSinceEpoch();
    sendLibraryRootCommand(
        BinaryBridgeCodec::CmdAddRoot,
        normalized,
        normalizeRootNameArg(name));
}

void BridgeClient::setLibraryRootName(const QString &path, const QString &name) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    sendLibraryRootCommand(
        BinaryBridgeCodec::CmdRenameRoot,
        normalized,
        normalizeRootNameArg(name));
}

void BridgeClient::removeLibraryRoot(const QString &path) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    sendLibraryRootCommand(BinaryBridgeCodec::CmdRemoveRoot, normalized);
}

void BridgeClient::rescanLibraryRoot(const QString &path) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    sendLibraryRootCommand(BinaryBridgeCodec::CmdRescanRoot, normalized);
}

void BridgeClient::rescanAllLibraryRoots() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdRescanAll));
}

void BridgeClient::setLibraryNodeExpanded(const QString &key, bool expanded) {
    const QString normalized = key.trimmed();
    if (normalized.isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandStringBool(
        BinaryBridgeCodec::CmdSetNodeExpanded,
        normalized,
        expanded));
}

void BridgeClient::setLibraryViewState(
    const QString &selectionKey,
    const QString &anchorKey,
    double anchorOffset) {
    if (!std::isfinite(anchorOffset)) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandLibraryViewState(
        BinaryBridgeCodec::CmdSetLibraryViewState,
        selectionKey.trimmed(),
        anchorKey.trimmed(),
        static_cast<float>(std::clamp(
            anchorOffset, -kMaxLibraryViewAnchorOffset, kMaxLibraryViewAnchorOffset))));
}

void BridgeClient::showTrackInLibrary(const QString &path) {
    const QString normalized = normalizeLocalPathArg(path);
    if (normalized.isEmpty()) {
        return;
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(
        BinaryBridgeCodec::CmdShowTrackInLibrary,
        normalized));
}

void BridgeClient::setLibrarySortMode(int mode) {
    const int clamped = std::clamp(mode, 0, 1);
    if (m_librarySortMode != clamped) {
        m_librarySortMode = clamped;
        scheduleLibraryChanged();
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandI32(
        BinaryBridgeCodec::CmdSetLibrarySortMode,
        static_cast<qint32>(clamped)));
}

bool BridgeClient::globalSearchCanExpand() const {
    if (m_globalSearchBusy) return false;
    const int counts[3] = {m_globalSearchArtistCount, m_globalSearchAlbumCount, m_globalSearchTrackCount};
    for (int i = 0; i < 3; ++i) {
        if (m_globalSearchLimits[i] < static_cast<quint32>(GlobalSearchResultsModel::kMaxShownPerType)
            && counts[i] < m_globalSearchTotals.value(i).toInt()) {
            return true;
        }
    }
    return false;
}

void BridgeClient::expandGlobalSearch(const QString &rowType) {
    if (!globalSearchCanExpand() || m_pendingGlobalSearchQuery.isEmpty()) return;
    // Enough for every result of this type; the other types keep their
    // limits, so a section expanded before stays so and the rest keep
    // their first results and their "Show all" (#1043).
    const int type = QStringList{QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("track")}
                         .indexOf(rowType);
    const int counts[3] = {m_globalSearchArtistCount, m_globalSearchAlbumCount, m_globalSearchTrackCount};
    const auto maxLimit = static_cast<quint32>(GlobalSearchResultsModel::kMaxShownPerType);
    bool raised = false;
    for (int i = 0; i < 3; ++i) {
        const int total = m_globalSearchTotals.value(i).toInt();
        if ((type >= 0 && i != type) || counts[i] >= total) continue;
        const quint32 wanted = std::min(maxLimit, std::max(m_globalSearchLimits[i], static_cast<quint32>(total)));
        raised = raised || wanted != m_globalSearchLimits[i];
        m_globalSearchLimits[i] = wanted;
    }
    if (!raised) return;
    m_globalSearchBusy = true;
    emit globalSearchResultsChanged();
    flushGlobalSearchQuery();
}

void BridgeClient::setGlobalSearchQuery(const QString &query) {
    const QString nextQuery = canonicalizeSearchQuery(query);
    const int trimmedChars = nextQuery.size();
    const int nextDebounceMs =
        trimmedChars <= m_globalSearchShortDebounceChars
        ? m_globalSearchShortDebounceMs
        : m_globalSearchDebounceMs;
    if (m_globalSearchDebounceTimer.interval() != nextDebounceMs) {
        m_globalSearchDebounceTimer.setInterval(nextDebounceMs);
    }
    if (!m_globalSearchDebounceTimer.isActive()
        && m_pendingGlobalSearchQuery == nextQuery
        && m_lastGlobalSearchQuerySent == nextQuery) {
        return;
    }
    if (m_pendingGlobalSearchQuery == nextQuery && m_globalSearchDebounceTimer.isActive()) {
        return;
    }
    m_pendingGlobalSearchQuery = nextQuery;
    m_globalSearchLimits = {};
    m_globalSearchModel.resetShownSections();
    m_globalSearchBusy = !nextQuery.isEmpty();
    m_searchModelApplyTimer.stop();
    m_deferredSearchDisplayRows.clear();
    emit globalSearchResultsChanged();

    if (nextQuery.trimmed().isEmpty()) {
        bool changed = false;
        if (m_publishLegacySearchLists) {
            if (!m_globalSearchArtistResults.isEmpty()) {
                m_globalSearchArtistResults.clear();
                changed = true;
            }
            if (!m_globalSearchAlbumResults.isEmpty()) {
                m_globalSearchAlbumResults.clear();
                changed = true;
            }
            if (!m_globalSearchTrackResults.isEmpty()) {
                m_globalSearchTrackResults.clear();
                changed = true;
            }
        }
        if (m_globalSearchArtistCount != 0 || m_globalSearchAlbumCount != 0
            || m_globalSearchTrackCount != 0) {
            m_globalSearchArtistCount = 0;
            m_globalSearchAlbumCount = 0;
            m_globalSearchTrackCount = 0;
            changed = true;
        }
        if (m_searchModelApplyTimer.isActive()) {
            m_searchModelApplyTimer.stop();
            m_deferredSearchDisplayRows.clear();
            changed = true;
        }
        if (m_globalSearchModel.rowCount() > 0 && !m_globalSearchModelRetained) {
            m_globalSearchModelRetained = true;
            changed = true;
        }
        if (changed) {
            emit globalSearchResultsChanged();
        }
        m_globalSearchTotals = {0, 0, 0};
        m_globalSearchSuggestion.clear();
        m_deferredSearchSuggestion.clear();
        m_globalSearchResultsQuery.clear();
        emit globalSearchResultsChanged();
        m_globalSearchSentAtMs.clear();
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("clear query"));
        }
        m_globalSearchDebounceTimer.stop();
        flushGlobalSearchQuery();
        return;
    }

    m_globalSearchDebounceTimer.start();
}

void BridgeClient::searchCurrentTrackArtworkSuggestions() {
    const QString album = m_currentTrackAlbum.trimmed();
    const QString artist = m_currentTrackArtist.trimmed();
    // The suggestions are for this track's album, so applying one changes
    // it even after playback has moved on to another.
    m_itunesArtworkTarget = QVariantMap{
        {QStringLiteral("trackPath"), m_currentTrackPath},
        {QStringLiteral("album"), album},
        {QStringLiteral("artist"), artist},
        {QStringLiteral("coverPath"), m_currentTrackCoverPath},
    };
    if (m_currentTrackCoverNamed.isValid()) {
        m_itunesArtworkTarget.insert(QStringLiteral("coverNamed"), m_currentTrackCoverNamed);
    }

    cancelItunesArtworkRequests();
    m_itunesArtworkGeneration++;
    m_itunesArtworkPreviews->reset(m_itunesArtworkGeneration);
    captureItunesArtworkRevision(m_itunesArtworkGeneration);
    m_itunesArtworkCandidates.clear();
    m_itunesArtworkResults.clear();
    m_itunesArtworkErrorText.clear();

    if (album.isEmpty() || artist.isEmpty()) {
        m_itunesArtworkLoading = false;
        m_itunesArtworkStatusText = i18nc("@info:status", "Album and artist metadata are required.");
        emit itunesArtworkChanged();
        return;
    }

    m_itunesArtworkLoading = true;
    m_itunesArtworkStatusText = i18nc("@info:status", "Searching iTunes…");
    emit itunesArtworkChanged();

    const quint64 generation = m_itunesArtworkGeneration;
    struct SearchAggregation {
        QVector<ItunesArtworkCandidate> candidates;
        QSet<QString> dedupKeys;
        QSet<qint64> artistLookupIds;
        int nextApiOrder{0};
        int pendingRequests{0};
        int successfulRequests{0};
        QString firstError;
        // The system's words for the first error.
        QString firstErrorDetail;
    };

    QStringList searchTerms;
    QSet<QString> seenSearchTerms;
    const QStringList rawTerms{
        artist + QStringLiteral(" ") + album,
        album,
        artist,
    };
    for (const QString &rawTerm : rawTerms) {
        const QString term = rawTerm.simplified();
        const QString termKey = normalizedItunesMatchKey(term);
        if (term.isEmpty() || seenSearchTerms.contains(termKey)) {
            continue;
        }
        seenSearchTerms.insert(termKey);
        searchTerms.push_back(term);
    }

    auto aggregation = std::make_shared<SearchAggregation>();
    aggregation->pendingRequests = searchTerms.size();

    auto albumPreviewStrings = [](const QJsonArray &results) {
        QStringList rawPreview;
        const int rawLimit = std::min(15, static_cast<int>(results.size()));
        rawPreview.reserve(rawLimit);
        for (int i = 0; i < rawLimit; ++i) {
            const QJsonObject previewObj = results[i].toObject();
            rawPreview.push_back(
                QStringLiteral("[%1] %2 | %3")
                    .arg(i)
                    .arg(previewObj.value(QStringLiteral("collectionName")).toString().trimmed(),
                         previewObj.value(QStringLiteral("artistName")).toString().trimmed()));
        }
        return rawPreview;
    };

    const QByteArray albumUtf8 = album.toUtf8();
    const QByteArray artistUtf8 = artist.toUtf8();

    auto addAlbumResults = [aggregation, albumUtf8, artistUtf8](const QJsonArray &results) {
        for (const QJsonValue &value : results) {
            const QJsonObject obj = value.toObject();
            const QString artworkUrl100 = obj.value(QStringLiteral("artworkUrl100")).toString();
            if (artworkUrl100.trimmed().isEmpty()) {
                continue;
            }
            const QString assetUrl = itunesArtworkUrl(artworkUrl100);
            if (assetUrl.isEmpty()) {
                continue;
            }

            const qint64 collectionId = static_cast<qint64>(
                obj.value(QStringLiteral("collectionId")).toDouble(-1));
            QString dedupKey;
            if (collectionId > 0) {
                dedupKey = QStringLiteral("id:%1").arg(collectionId);
            } else {
                dedupKey = obj.value(QStringLiteral("collectionViewUrl")).toString().trimmed();
                if (dedupKey.isEmpty()) {
                    dedupKey = QStringLiteral("%1|%2|%3")
                        .arg(obj.value(QStringLiteral("collectionName")).toString().trimmed(),
                             obj.value(QStringLiteral("artistName")).toString().trimmed(),
                             artworkUrl100.trimmed());
                }
            }
            if (aggregation->dedupKeys.contains(dedupKey)) {
                continue;
            }
            aggregation->dedupKeys.insert(dedupKey);

            ItunesArtworkCandidate candidate;
            candidate.albumTitle = obj.value(QStringLiteral("collectionName")).toString().trimmed();
            candidate.artistName = obj.value(QStringLiteral("artistName")).toString().trimmed();
            candidate.collectionUrl = obj.value(QStringLiteral("collectionViewUrl")).toString().trimmed();
            candidate.previewUrl = itunesArtworkPreviewUrl(artworkUrl100);
            candidate.assetUrl = assetUrl;
            const QByteArray candidateAlbumUtf8 = candidate.albumTitle.toUtf8();
            const QByteArray candidateArtistUtf8 = candidate.artistName.toUtf8();
            candidate.relevanceScore = ferrous_ffi_fuzzy_match_score(
                reinterpret_cast<const uint8_t *>(candidateAlbumUtf8.constData()),
                candidateAlbumUtf8.size(),
                reinterpret_cast<const uint8_t *>(candidateArtistUtf8.constData()),
                candidateArtistUtf8.size(),
                reinterpret_cast<const uint8_t *>(albumUtf8.constData()),
                albumUtf8.size(),
                reinterpret_cast<const uint8_t *>(artistUtf8.constData()),
                artistUtf8.size());
            candidate.apiOrder = aggregation->nextApiOrder++;
            aggregation->candidates.push_back(std::move(candidate));
        }
    };

    auto finalizeSearch = [this, aggregation, generation]() {
        std::stable_sort(
            aggregation->candidates.begin(),
            aggregation->candidates.end(),
            [](const ItunesArtworkCandidate &lhs, const ItunesArtworkCandidate &rhs) {
                if (lhs.relevanceScore != rhs.relevanceScore) {
                    return lhs.relevanceScore > rhs.relevanceScore;
                }
                return lhs.apiOrder < rhs.apiOrder;
        });
        if (aggregation->candidates.size() > kItunesArtworkResultDisplayLimit) {
            aggregation->candidates.resize(kItunesArtworkResultDisplayLimit);
        }

        m_itunesArtworkCandidates = aggregation->candidates;
        m_itunesArtworkResults.clear();
        if (aggregation->candidates.isEmpty()) {
            m_itunesArtworkLoading = false;
            if (aggregation->successfulRequests <= 0 && !aggregation->firstError.isEmpty()) {
                m_itunesArtworkStatusText = aggregation->firstError;
                m_itunesArtworkErrorText = aggregation->firstErrorDetail.isEmpty()
                    ? aggregation->firstError : aggregation->firstErrorDetail;
            } else {
                m_itunesArtworkStatusText = i18nc("@info:status under the heading No artwork found",
                                                  "iTunes has no suggestions for this album.");
            }
            emit itunesArtworkChanged();
            return;
        }

        QVariantList rows;
        rows.reserve(aggregation->candidates.size());
        for (int i = 0; i < aggregation->candidates.size(); ++i) {
            const auto &candidate = aggregation->candidates[i];
            QVariantMap row;
            row.insert(QStringLiteral("albumTitle"), candidate.albumTitle);
            row.insert(QStringLiteral("artistName"), candidate.artistName);
            row.insert(QStringLiteral("collectionUrl"), candidate.collectionUrl);
            // Fetched here when the engine shows it: the engine loads
            // nothing from the network.
            row.insert(QStringLiteral("previewSource"),
                       candidate.previewUrl.isEmpty() ? QString() : ItunesPreviewStore::urlFor(generation, i));
            row.insert(QStringLiteral("normalizedPath"), QString());
            row.insert(QStringLiteral("normalizedUrl"), QString());
            row.insert(QStringLiteral("downloadPath"), QString());
            row.insert(QStringLiteral("sortIndex"), i);
            row.insert(QStringLiteral("assetReady"), false);
            row.insert(QStringLiteral("assetLoading"), false);
            row.insert(QStringLiteral("assetError"), QString());
            row.insert(
                QStringLiteral("detailStatusText"),
                itunesArtworkPendingDetailsText());
            rows.push_back(row);
        }

        m_itunesArtworkResults = rows;
        m_itunesArtworkLoading = false;
        m_itunesArtworkStatusText = itunesArtworkFoundText(static_cast<int>(rows.size()));
        emit itunesArtworkChanged();
    };

    auto dispatchArtistLookup = [this, generation, album, artist, aggregation, finalizeSearch, albumPreviewStrings, addAlbumResults](qint64 artistId) {
        if (artistId <= 0 || aggregation->artistLookupIds.contains(artistId)) {
            return;
        }
        aggregation->artistLookupIds.insert(artistId);
        aggregation->pendingRequests += 1;

        QUrl url(QStringLiteral("https://itunes.apple.com/lookup"));
        QUrlQuery query(url);
        query.addQueryItem(QStringLiteral("id"), QString::number(artistId));
        query.addQueryItem(QStringLiteral("country"), QStringLiteral("fi"));
        query.addQueryItem(QStringLiteral("entity"), QStringLiteral("album"));
        query.addQueryItem(
            QStringLiteral("limit"),
            QString::number(kItunesArtworkSearchRequestLimit));
        url.setQuery(query);

        QNetworkRequest request(url);
        request.setTransferTimeout(30000);
        auto *reply = m_itunesArtworkNetwork->get(request);
        m_itunesArtworkReplies.insert(reply);

        connect(reply, &QNetworkReply::finished, this, [this, reply, generation, aggregation, finalizeSearch, artistId, albumPreviewStrings, addAlbumResults]() {
            m_itunesArtworkReplies.remove(reply);
            const bool stale = generation != m_itunesArtworkGeneration;
            const auto error = reply->error();
            const QString errorText = reply->errorString();
            const QByteArray payload = reply->readAll();
            reply->deleteLater();
            if (stale) {
                return;
            }

            aggregation->pendingRequests = std::max(0, aggregation->pendingRequests - 1);
            if (error != QNetworkReply::NoError) {
            } else {
                aggregation->successfulRequests += 1;
                const auto doc = QJsonDocument::fromJson(payload);
                const auto results = doc.object().value(QStringLiteral("results")).toArray();
                addAlbumResults(results);
            }

            if (aggregation->pendingRequests == 0) {
                finalizeSearch();
            }
        });
    };

    for (const QString &searchTerm : searchTerms) {
        QUrl url(QStringLiteral("https://itunes.apple.com/search"));
        QUrlQuery query(url);
        query.addQueryItem(QStringLiteral("term"), searchTerm);
        query.addQueryItem(QStringLiteral("country"), QStringLiteral("fi"));
        query.addQueryItem(QStringLiteral("entity"), QStringLiteral("album"));
        query.addQueryItem(
            QStringLiteral("limit"),
            QString::number(kItunesArtworkSearchRequestLimit));
        url.setQuery(query);

        QNetworkRequest request(url);
        request.setTransferTimeout(30000);
        auto *reply = m_itunesArtworkNetwork->get(request);
        m_itunesArtworkReplies.insert(reply);

        connect(reply, &QNetworkReply::finished, this, [this, reply, generation, album, artist, aggregation, finalizeSearch, searchTerm, albumPreviewStrings, addAlbumResults, dispatchArtistLookup]() {
            m_itunesArtworkReplies.remove(reply);
            const bool stale = generation != m_itunesArtworkGeneration;
            const auto error = reply->error();
            const QString errorText = itunesSearchFailureText(error, reply->errorString());
            const QByteArray payload = reply->readAll();
            reply->deleteLater();
            if (stale) {
                return;
            }

            aggregation->pendingRequests = std::max(0, aggregation->pendingRequests - 1);
            if (error != QNetworkReply::NoError) {
                if (aggregation->firstError.isEmpty()) {
                    aggregation->firstError =
                        i18nc("@info:status", "iTunes search failed: %1", errorText);
                    aggregation->firstErrorDetail = errorText;
                }
            } else {
                aggregation->successfulRequests += 1;
                const auto doc = QJsonDocument::fromJson(payload);
                const auto results = doc.object().value(QStringLiteral("results")).toArray();
                addAlbumResults(results);

                if (normalizedItunesMatchKey(searchTerm) == normalizedItunesMatchKey(artist)) {
                    for (const QJsonValue &value : results) {
                        const QJsonObject obj = value.toObject();
                        const QString resultArtist = obj.value(QStringLiteral("artistName")).toString().trimmed();
                        if (normalizedItunesMatchKey(resultArtist) != normalizedItunesMatchKey(artist)) {
                            continue;
                        }
                        const qint64 artistId = static_cast<qint64>(
                            obj.value(QStringLiteral("artistId")).toDouble(-1));
                        if (artistId > 0) {
                            dispatchArtistLookup(artistId);
                        }
                    }
                }
            }

            if (aggregation->pendingRequests == 0) {
                finalizeSearch();
            }
        });
    }
}

void BridgeClient::clearItunesArtworkSuggestions() {
    cancelItunesArtworkRequests();
    m_itunesArtworkGeneration++;
    m_itunesArtworkPreviews->reset(m_itunesArtworkGeneration);
    m_itunesArtworkTarget.clear();
    m_itunesArtworkCandidates.clear();
    m_itunesArtworkResults.clear();
    m_itunesArtworkLoading = false;
    m_itunesArtworkStatusText.clear();
    m_itunesArtworkErrorText.clear();
    emit itunesArtworkChanged();
}

QVariantMap BridgeClient::itunesArtworkResultAt(int index) const {
    if (index < 0 || index >= m_itunesArtworkResults.size()) {
        return {};
    }
    return m_itunesArtworkResults[index].toMap();
}

void BridgeClient::requestImageFileDetails(const QString &path) {
    const auto key = imageFileKey(path);
    if (key.first.isEmpty() || m_imageFileDetailsCache.contains(key)) {
        return;
    }

    const quint64 generation = ++m_imageFileDetailsGeneration;
    cacheImageFileDetails(key, {generation, std::nullopt});
    const QPointer<BridgeClient> self(this);
    std::thread([self, key, generation]() {
        QVariantMap details = readImageFileDetails(key.first);
        QCoreApplication *app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [self, key, generation, details = std::move(details)]() mutable {
                if (!self) {
                    return;
                }
                self->applyImageFileDetailsResult(key, generation, std::move(details));
            },
            Qt::QueuedConnection);
    }).detach();
}

QVariantMap BridgeClient::cachedImageFileDetails(const QString &path) const {
    const auto it = m_imageFileDetailsCache.constFind(imageFileKey(path));
    return it != m_imageFileDetailsCache.cend() && it->details ? *it->details : QVariantMap{};
}

void BridgeClient::applyImageFileDetailsResult(
    const ImageFileKey &key, quint64 generation, QVariantMap details) {
    const auto it = m_imageFileDetailsCache.constFind(key);
    if (it == m_imageFileDetailsCache.cend() || it->generation != generation) {
        return;
    }
    const QString resolvedPath = details.value(QStringLiteral("path")).toString().trimmed();
    cacheImageFileDetails(key, {generation, std::move(details)});
    emit imageFileDetailsChanged(key.first);
    if (!resolvedPath.isEmpty() && resolvedPath != key.first) {
        emit imageFileDetailsChanged(resolvedPath);
    }
}

void BridgeClient::cacheImageFileDetails(const ImageFileKey &key, const ImageFileDetailsEntry &entry) {
    // The viewer and the search dialog can show different revisions of
    // one file. Only the newest request may update the unversioned paths.
    const auto store = [this, &entry](const ImageFileKey &alias) {
        const auto it = m_imageFileDetailsCache.constFind(alias);
        if (it == m_imageFileDetailsCache.cend() || it->generation <= entry.generation) {
            m_imageFileDetailsCache.insert(alias, entry);
        }
    };
    store(key);
    if (key.second != 0) {
        store({key.first, 0});
    }
    if (!entry.details) {
        return;
    }
    const QString resolvedPath = entry.details->value(QStringLiteral("path")).toString().trimmed();
    if (!resolvedPath.isEmpty() && resolvedPath != key.first) {
        store({resolvedPath, key.second});
        if (key.second != 0) {
            store({resolvedPath, 0});
        }
    }
    if (m_imageFileDetailsCache.size() > 4096) {
        m_imageFileDetailsCache.removeIf([&entry](const auto &it) {
            return it.value().details && it.value().generation < entry.generation;
        });
    }
}

void BridgeClient::prepareItunesArtworkSuggestion(int index) {
    if (index < 0 || index >= m_itunesArtworkCandidates.size()) {
        return;
    }

    QVariantMap row = itunesArtworkResultAt(index);
    if (row.isEmpty()) {
        return;
    }
    if (row.value(QStringLiteral("assetReady")).toBool()
        || row.value(QStringLiteral("assetLoading")).toBool()) {
        return;
    }

    row.insert(QStringLiteral("assetLoading"), true);
    row.insert(QStringLiteral("assetError"), QString());
    row.insert(QStringLiteral("detailStatusText"), itunesArtworkLoadingDetailsText());
    updateItunesArtworkResult(index, row);
    startItunesArtworkAssetDownload(index);
}

void BridgeClient::applyItunesArtworkSuggestion(int index) {
    if (index < 0 || index >= m_itunesArtworkResults.size()) {
        return;
    }
    const QVariantMap row = m_itunesArtworkResults[index].toMap();
    const QString normalizedPath = normalizeLocalPathArg(
        row.value(QStringLiteral("normalizedPath")).toString());
    const QString trackPath = normalizeLocalPathArg(
        m_itunesArtworkTarget.value(QStringLiteral("trackPath")).toString());
    if (normalizedPath.isEmpty() || trackPath.isEmpty()) {
        if (trackPath.isEmpty()) {
            return;
        }
        prepareItunesArtworkSuggestion(index);
        return;
    }
    const QVariant revision = m_itunesArtworkTarget.value(QStringLiteral("revision"));
    if (revision.toString().isEmpty()) {
        reportError(BinaryBridgeCodec::ErrorCategoryLibrary,
                    revision.isValid()
                        ? i18nc("@info", "The album art was not applied because the track or "
                                         "its cover couldn’t be checked. Search again.")
                        : i18nc("@info", "The album art was not applied: the track is still "
                                         "being checked. Try again in a moment."),
                    trackPath);
        return;
    }

    // The new cover reaches the views with a new path or cover stamp from
    // the backend, which reloads it.
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandApplyAlbumArt(
        trackPath, normalizedPath, revision.toString()));
}

void BridgeClient::captureItunesArtworkRevision(quint64 generation) {
    const QString trackPath =
        normalizeLocalPathArg(m_itunesArtworkTarget.value(QStringLiteral("trackPath")).toString());
    if (trackPath.isEmpty()) {
        return;
    }
    // A stalled mount must not block the UI, the bridge or shutdown.
    QPointer<BridgeClient> self(this);
    std::thread([self, trackPath, generation]() {
        const QByteArray path = trackPath.toUtf8();
        std::size_t len = 0;
        auto *raw = ferrous_ffi_artwork_revision(
            reinterpret_cast<const std::uint8_t *>(path.constData()),
            static_cast<std::size_t>(path.size()), &len);
        QString revision;
        if (raw != nullptr) {
            revision = QString::fromUtf8(reinterpret_cast<const char *>(raw), static_cast<qsizetype>(len));
            ferrous_ffi_tag_editor_free_buffer(raw, len);
        }
        QMetaObject::invokeMethod(qApp, [self, generation, revision]() {
            if (self != nullptr) {
                self->setItunesArtworkRevision(generation, revision);
            }
        });
    }).detach();
}

void BridgeClient::setItunesArtworkRevision(quint64 generation, const QString &revision) {
    if (m_itunesArtworkGeneration == generation) {
        m_itunesArtworkTarget.insert(QStringLiteral("revision"), revision);
    }
}

void BridgeClient::openInFileBrowser(const QString &path) {
    if (path.trimmed().isEmpty()) {
        return;
    }
    const bool ok = openUrlInFileBrowser(path, false);
    if (!ok) {
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18nc("@info %1 is an application", "failed to open in %1: %2", m_fileBrowserName, path),
                    path);
    }
}

void BridgeClient::openContainingFolder(const QString &path) {
    if (path.trimmed().isEmpty()) {
        return;
    }
    const bool ok = openUrlInFileBrowser(path, true);
    if (!ok) {
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18nc("@info %1 is an application", "failed to open containing folder in %1: %2",
                          m_fileBrowserName, path),
                    path);
    }
}

void BridgeClient::refreshEditedPaths(const QStringList &paths) {
    sendPathListCommand(
        BinaryBridgeCodec::CmdRefreshEditedPaths,
        paths,
        ki18ncp("@info",
                "The edits to %1 file were saved, but the list is over the %2 MiB "
                "the backend takes in one command, so the library does not show "
                "them yet. Rescan the library to update it.",
                "The edits to %1 files were saved, but the list is over the %2 MiB "
                "the backend takes in one command, so the library does not show "
                "them yet. Rescan the library to update it."));
}

std::shared_ptr<FerrousFfiRenameGate> BridgeClient::renameGate() const {
    if (m_ffiBridge == nullptr) {
        return {};
    }
    // Taking the reference does not lock the gate, so the UI thread may do it.
    return std::shared_ptr<FerrousFfiRenameGate>(
        ferrous_ffi_bridge_rename_gate(m_ffiBridge), ferrous_ffi_rename_gate_free);
}

QVariantMap BridgeClient::imageFileDetails(const QString &path) const {
    return readImageFileDetails(path);
}

void BridgeClient::scanRoot(const QString &path) {
    addLibraryRoot(path);
}

void BridgeClient::scanDefaultMusicRoot() {
    const QString home = QDir::homePath();
    const QString music = QDir(home).filePath(QStringLiteral("Music"));
    scanRoot(music);
}

void BridgeClient::requestSnapshot() {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdRequestSnapshot));
}

quint32 BridgeClient::saveStateBeforeQuit() {
    // 0 is never an attempt, so callers can use it for none.
    m_lastStateSaveRequestId = m_lastStateSaveRequestId == std::numeric_limits<quint32>::max()
        ? 1
        : m_lastStateSaveRequestId + 1;
    const quint32 requestId = m_lastStateSaveRequestId;
    if (m_backendFailure.isEmpty()
        && sendBinaryCommand(
            BinaryBridgeCodec::encodeCommandU32(BinaryBridgeCodec::CmdSaveState, requestId))) {
        return requestId;
    }
    // Answer after the caller has returned, as the backend would.
    QMetaObject::invokeMethod(
        this,
        [this, requestId]() {
            QVariantMap failure = quitSaveFailureMap(
                BinaryBridgeCodec::QuitSaveSettings | BinaryBridgeCodec::QuitSaveQueue, {}, QString());
            failure.insert(QStringLiteral("cause"), QStringLiteral("engineStopped"));
            emit stateSaveFinished(requestId, false, failure);
        },
        Qt::QueuedConnection);
    return requestId;
}

void BridgeClient::shutdown() {
    shutdownBridgeGracefully();
}

QVariantMap BridgeClient::quitSaveFailureMap(quint8 subjects, const QList<BinaryBridgeCodec::QuitSaveReason> &reasons,
                                             const QString &detail) {
    const auto causeCode = [](quint8 cause) -> QString {
        switch (cause) {
        case BinaryBridgeCodec::QuitSaveCausePermission:
            return QStringLiteral("permission");
        case BinaryBridgeCodec::QuitSaveCauseReadOnlyFileSystem:
            return QStringLiteral("readOnlyFileSystem");
        case BinaryBridgeCodec::QuitSaveCauseNoSpace:
            return QStringLiteral("noSpace");
        case BinaryBridgeCodec::QuitSaveCauseBusy:
            return QStringLiteral("busy");
        case BinaryBridgeCodec::QuitSaveCauseNotLoaded:
            return QStringLiteral("notLoaded");
        default:
            return {};
        }
    };
    QVariantList reasonMaps;
    reasonMaps.reserve(reasons.size());
    for (const BinaryBridgeCodec::QuitSaveReason &reason : reasons) {
        reasonMaps.push_back(QVariantMap{
            {QStringLiteral("cause"), causeCode(reason.cause)},
            {QStringLiteral("folder"), reason.folder},
        });
    }
    return {
        {QStringLiteral("settings"), (subjects & BinaryBridgeCodec::QuitSaveSettings) != 0},
        {QStringLiteral("queue"), (subjects & BinaryBridgeCodec::QuitSaveQueue) != 0},
        {QStringLiteral("scrobbles"), (subjects & BinaryBridgeCodec::QuitSaveScrobbles) != 0},
        {QStringLiteral("reasons"), reasonMaps},
        {QStringLiteral("detail"), detail},
    };
}

void BridgeClient::clearDiagnostics() {
    m_diagnosticsFlushTimer.stop();
    // The lines logged before the clear go with it, and those already
    // handed to the writer are removed with the log; none logged after.
    m_diagnosticsQueue->discard([this]() { m_diagnosticsWriter->removeLog(m_diagnosticsLogPath); });
    m_diagnosticsLines.clear();
    // A read asked for before is of the old log.
    ++m_diagnosticsReadGeneration;
    m_diagnosticsLoading = false;
    notifyDiagnosticsChanged();
    logDiagnostic(QStringLiteral("ui"), QStringLiteral("diagnostics cleared"));
}

void BridgeClient::reloadDiagnosticsFromDisk() {
    const quint64 generation = ++m_diagnosticsReadGeneration;
    const QString logPath = m_diagnosticsLogPath;
    QStringList queued;
    // The writer reads after the lines queued before, which this object
    // takes at the same time, so the read and the lines logged since have
    // each line once; and the GUI thread never waits for the disk. The
    // writer is this object's, and stops before it is gone, so `this`
    // outlives the task; the result is posted to it, and dropped with it.
    m_diagnosticsQueue->flushAndTake([&](QStringList lines) {
        queued = std::move(lines);
        const quint64 loggedBefore = m_diagnosticsLinesLogged + static_cast<quint64>(queued.size());
        m_diagnosticsWriter->then([this, generation, loggedBefore, logPath]() {
            QStringList read = DiagnosticsLog::readLastLines(logPath, kMaxDiagnosticsLines);
            QMetaObject::invokeMethod(
                this,
                [this, generation, loggedBefore, logPath, read = std::move(read)]() mutable {
                    applyDiagnosticsRead(generation, loggedBefore, logPath, std::move(read));
                },
                Qt::QueuedConnection);
        });
    });
    addDiagnosticLines(queued);
    if (!m_diagnosticsLoading) {
        m_diagnosticsLoading = true;
        notifyDiagnosticsChanged();
    }
    scheduleDiagnosticsFlush(false);
}

void BridgeClient::applyDiagnosticsRead(quint64 generation, quint64 loggedBefore,
                                        const QString &logPath, QStringList lines) {
    if (generation != m_diagnosticsReadGeneration || logPath != m_diagnosticsLogPath) {
        return;
    }
    // The lines logged since the read was asked for came after it.
    const auto since = static_cast<qsizetype>(
        std::min<quint64>(m_diagnosticsLinesLogged - loggedBefore,
                          static_cast<quint64>(m_diagnosticsLines.size())));
    lines += m_diagnosticsLines.mid(m_diagnosticsLines.size() - since);
    if (lines.size() > kMaxDiagnosticsLines) {
        lines = lines.mid(lines.size() - kMaxDiagnosticsLines);
    }
    m_diagnosticsLines = std::move(lines);
    m_diagnosticsLoading = false;
    notifyDiagnosticsChanged();
}

void BridgeClient::logDiagnostic(const QString &category, const QString &message) {
    const QString cat = category.trimmed().isEmpty() ? QStringLiteral("app") : category.trimmed();
    QString msg = message;
    msg.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    msg.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
    // After the lines other threads queued, which were stamped before it.
    addDiagnosticLines(m_diagnosticsQueue->takeWith(cat, msg));
    // The file takes it, and Diagnostics the lines, a batch at a time.
    scheduleDiagnosticsFlush(true);
}

void BridgeClient::takeQueuedDiagnosticLines() {
    // The file has them already.
    addDiagnosticLines(m_diagnosticsQueue->take());
    scheduleDiagnosticsFlush(false);
}

void BridgeClient::addDiagnosticLines(const QStringList &lines) {
    for (const QString &line : lines) {
        appendDiagnosticLine(line);
    }
}

void BridgeClient::scheduleDiagnosticsFlush(bool forTheLog) {
    if ((forTheLog || !m_pendingDiagnosticsShownLines.isEmpty())
        && !m_diagnosticsFlushTimer.isActive()) {
        m_diagnosticsFlushTimer.start();
    }
}

void BridgeClient::logInfo(const QString &category, const QString &message) {
    logDiagnostic(category, QStringLiteral("info: ") + message);
}

bool BridgeClient::debugLoggingEnabled() {
    static const bool enabled =
        qEnvironmentVariable("FERROUS_LOG").trimmed().compare(QLatin1String("debug"), Qt::CaseInsensitive)
        == 0;
    return enabled;
}

void BridgeClient::logDebug(const QString &category, const QString &message) {
    if (debugLoggingEnabled()) {
        logDiagnostic(category, QStringLiteral("debug: ") + message);
    }
}

QString BridgeClient::diagnosticsTextWithoutPaths() const {
    DiagnosticsLog::PathRedaction redaction;
    redaction.libraryRoots = m_libraryRoots;
    redaction.homePath = QDir::homePath();
    // Ferrous's own folders tell nothing about the library.
    for (const auto location : {QStandardPaths::GenericConfigLocation,
                                QStandardPaths::GenericDataLocation,
                                QStandardPaths::GenericCacheLocation}) {
        const QString base = QStandardPaths::writableLocation(location);
        if (!base.isEmpty()) {
            redaction.keptFolders.push_back(QDir(base).filePath(QStringLiteral("ferrous")));
        }
    }
    if (!m_diagnosticsLogPath.isEmpty()) {
        redaction.keptFolders.push_back(QFileInfo(m_diagnosticsLogPath).absolutePath());
    }
    return DiagnosticsLog::withoutPaths(diagnosticsText(), redaction);
}

void BridgeClient::copyDiagnosticsWithoutPaths() {
    // The clipboard is a GUI application's.
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance()) == nullptr) {
        return;
    }
    // With the lines other threads logged before the click.
    takeQueuedDiagnosticLines();
    if (QClipboard *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(diagnosticsTextWithoutPaths());
    }
}

void BridgeClient::flushDiagnostics() {
    addDiagnosticLines(m_diagnosticsQueue->take());
    showPendingDiagnosticLines();
    flushPendingDiagnosticDiskLines();
}

void BridgeClient::setDiagnosticsShown(bool shown) {
    if (m_diagnosticsShown == shown) {
        return;
    }
    m_diagnosticsShown = shown;
    // Opening, it takes diagnosticsText, which has them; closed, it takes
    // none.
    m_pendingDiagnosticsShownLines.clear();
    m_pendingDiagnosticsShownDrops = 0;
    emit diagnosticsShownChanged();
}

void BridgeClient::logProfileDiagnostic(const QString &category, const QString &message) const {
    QString msg = message;
    msg.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    msg.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
    const QString cat = category.trimmed().isEmpty() ? QStringLiteral("ui-prof") : category.trimmed();
    const QByteArray line = QStringLiteral("[%1] %2").arg(cat, msg).toUtf8();
    std::fprintf(stderr, "%s\n", line.constData());
}

void BridgeClient::appendDiagnosticLine(const QString &line) {
    if (line.isEmpty()) {
        return;
    }
    m_diagnosticsLines.push_back(line);
    ++m_diagnosticsLinesLogged;
    if (m_diagnosticsLines.size() > kMaxDiagnosticsLines) {
        const int removeCount = m_diagnosticsLines.size() - kMaxDiagnosticsLines;
        m_diagnosticsLines.erase(
            m_diagnosticsLines.begin(),
            m_diagnosticsLines.begin() + removeCount);
        if (m_diagnosticsShown) {
            m_pendingDiagnosticsShownDrops += removeCount;
        }
    }
    if (m_diagnosticsShown) {
        m_pendingDiagnosticsShownLines.push_back(line);
        // Of a burst, the lines the log keeps: the one dropped was never
        // shown.
        if (m_pendingDiagnosticsShownLines.size() > kMaxDiagnosticsLines) {
            m_pendingDiagnosticsShownLines.removeFirst();
            --m_pendingDiagnosticsShownDrops;
        }
    }
}

void BridgeClient::flushPendingDiagnosticDiskLines() {
    m_diagnosticsQueue->flush();
}

void BridgeClient::showPendingDiagnosticLines() {
    if (m_pendingDiagnosticsShownLines.isEmpty()) {
        return;
    }
    const QString lines = m_pendingDiagnosticsShownLines.join(QLatin1Char('\n'));
    const int dropped = m_pendingDiagnosticsShownDrops;
    m_pendingDiagnosticsShownLines.clear();
    m_pendingDiagnosticsShownDrops = 0;
    emit diagnosticsLinesAdded(lines, dropped);
}

void BridgeClient::notifyDiagnosticsChanged() {
    // diagnosticsText has the lines that were still to show.
    m_pendingDiagnosticsShownLines.clear();
    m_pendingDiagnosticsShownDrops = 0;
    emit diagnosticsChanged();
}

QString BridgeClient::resolveDiagnosticsLogPath() {
    return DiagnosticsLog::defaultLogPath();
}

bool BridgeClient::processSearchResultsFrame(const BinaryBridgeCodec::DecodedSearchResults &frame) {
    SearchWorkerOutputFrame out;
    out.seq = frame.seq;
    out.suggestion = frame.suggestion;
    out.refresh = frame.refresh;
    for (auto total : frame.totals) out.totals.push_back(total);
    QHash<QString, QString> coverUrlCache;
    coverUrlCache.reserve(frame.rows.size());
    const auto coverUrlForSearchRow = [&coverUrlCache](
        const QString &coverPath, quint64 coverStamp) {
        if (coverPath.isEmpty()) {
            return QString{};
        }
        const QString key = QString::number(coverStamp) + QLatin1Char('|') + coverPath;
        const auto existing = coverUrlCache.constFind(key);
        if (existing != coverUrlCache.constEnd()) {
            return existing.value();
        }
        const QString coverUrl = searchCoverUrlFast(coverPath, coverStamp);
        coverUrlCache.insert(key, coverUrl);
        return coverUrl;
    };
    QVector<GlobalSearchResultsModel::SearchDisplayRow> artistRows;
    QVector<GlobalSearchResultsModel::SearchDisplayRow> albumRows;
    QVector<GlobalSearchResultsModel::SearchDisplayRow> trackRows;
    artistRows.reserve(frame.rows.size());
    albumRows.reserve(frame.rows.size());
    trackRows.reserve(frame.rows.size());
    if (m_publishLegacySearchLists) {
        out.artistRows.reserve(frame.rows.size());
        out.albumRows.reserve(frame.rows.size());
        out.trackRows.reserve(frame.rows.size());
    }
    for (const auto &row : frame.rows) {
        QString rowTypeLabel;
        switch (row.rowType) {
        case BinaryBridgeCodec::SearchRowArtist:
            rowTypeLabel = QStringLiteral("artist");
            break;
        case BinaryBridgeCodec::SearchRowAlbum:
            rowTypeLabel = QStringLiteral("album");
            break;
        case BinaryBridgeCodec::SearchRowTrack:
            rowTypeLabel = QStringLiteral("track");
            break;
        default:
            break;
        }
        if (rowTypeLabel.isEmpty()) {
            continue;
        }

        GlobalSearchResultsModel::SearchDisplayRow item;
        item.kind = QStringLiteral("item");
        item.rowType = rowTypeLabel;
        item.score = row.score;
        item.matchDetail = row.matchDetail;
        item.label = row.label;
        item.artist = row.artist;
        item.album = row.album;
        item.rootLabel = row.rootLabel;
        item.genre = row.genre;
        item.coverPath = row.coverPath;
        item.coverUrl = coverUrlForSearchRow(row.coverPath, row.coverStamp);
        item.artistKey = row.artistKey;
        item.albumKey = row.albumKey;
        item.sectionKey = row.sectionKey;
        item.trackKey = row.trackKey;
        item.trackPath = row.trackPath;
        item.year = row.year;
        item.trackNumber = row.trackNumber;
        item.count = row.count;
        item.lengthSeconds = row.lengthSeconds;
        // –:–– when not known, as the queue writes it.
        item.lengthText = formatDurationCompact(static_cast<double>(row.lengthSeconds));

        QVariantMap legacyItem;
        if (m_publishLegacySearchLists) {
            legacyItem.insert(QStringLiteral("rowType"), row.rowType);
            legacyItem.insert(QStringLiteral("score"), row.score);
            legacyItem.insert(QStringLiteral("label"), row.label);
            legacyItem.insert(QStringLiteral("artist"), row.artist);
            legacyItem.insert(QStringLiteral("album"), row.album);
            legacyItem.insert(QStringLiteral("rootLabel"), row.rootLabel);
            legacyItem.insert(QStringLiteral("genre"), row.genre);
            legacyItem.insert(QStringLiteral("count"), row.count);
            legacyItem.insert(QStringLiteral("coverPath"), row.coverPath);
            legacyItem.insert(QStringLiteral("coverUrl"), item.coverUrl);
            legacyItem.insert(QStringLiteral("artistKey"), row.artistKey);
            legacyItem.insert(QStringLiteral("albumKey"), row.albumKey);
            legacyItem.insert(QStringLiteral("sectionKey"), row.sectionKey);
            legacyItem.insert(QStringLiteral("trackKey"), row.trackKey);
            legacyItem.insert(QStringLiteral("trackPath"), row.trackPath);
            if (row.year != std::numeric_limits<int>::min()) {
                legacyItem.insert(QStringLiteral("year"), row.year);
            } else {
                legacyItem.insert(QStringLiteral("year"), QVariant{});
            }
            if (row.trackNumber > 0) {
                legacyItem.insert(QStringLiteral("trackNumber"), row.trackNumber);
            } else {
                legacyItem.insert(QStringLiteral("trackNumber"), QVariant{});
            }
            legacyItem.insert(QStringLiteral("lengthSeconds"), row.lengthSeconds);
            legacyItem.insert(QStringLiteral("lengthText"), item.lengthText);
        }
        switch (row.rowType) {
        case BinaryBridgeCodec::SearchRowArtist:
            artistRows.push_back(std::move(item));
            if (m_publishLegacySearchLists) {
                out.artistRows.push_back(std::move(legacyItem));
            }
            break;
        case BinaryBridgeCodec::SearchRowAlbum:
            albumRows.push_back(std::move(item));
            if (m_publishLegacySearchLists) {
                out.albumRows.push_back(std::move(legacyItem));
            }
            break;
        case BinaryBridgeCodec::SearchRowTrack:
            trackRows.push_back(std::move(item));
            if (m_publishLegacySearchLists) {
                out.trackRows.push_back(std::move(legacyItem));
            }
            break;
        default:
            break;
        }
    }
    const auto appendSection = [&out](
                                   const QString &title,
                                   const QString &rowType,
                                   const QVector<GlobalSearchResultsModel::SearchDisplayRow> &sourceRows) {
        if (sourceRows.isEmpty()) {
            return;
        }
        GlobalSearchResultsModel::SearchDisplayRow sectionRow;
        sectionRow.kind = QStringLiteral("section");
        sectionRow.sectionTitle = title;
        sectionRow.rowType = rowType;
        out.displayRows.push_back(std::move(sectionRow));

        GlobalSearchResultsModel::SearchDisplayRow columnsRow;
        columnsRow.kind = QStringLiteral("columns");
        columnsRow.rowType = rowType;
        out.displayRows.push_back(std::move(columnsRow));

        out.displayRows.reserve(out.displayRows.size() + sourceRows.size());
        for (const auto &source : sourceRows) {
            out.displayRows.push_back(source);
        }
    };
    out.artistCount = artistRows.size();
    out.albumCount = albumRows.size();
    out.trackCount = trackRows.size();
    out.displayRows.reserve(
        artistRows.size() + albumRows.size() + trackRows.size() + 6);
    appendSection(QStringLiteral("Artists"), QStringLiteral("artist"), artistRows);
    appendSection(QStringLiteral("Albums"), QStringLiteral("album"), albumRows);
    appendSection(QStringLiteral("Tracks"), QStringLiteral("track"), trackRows);
    return applyPreparedSearchResultsFrame(std::move(out));
}

bool BridgeClient::applyPreparedSearchResultsFrame(SearchWorkerOutputFrame frame) {
    m_searchFramesReceived++;
    if (!frame.decodeError.isEmpty()) {
        m_searchFramesDecodeErrors++;
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("decode error seq=%1 error=%2")
                    .arg(frame.seq)
                    .arg(frame.decodeError));
        }
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18nc("@info", "invalid search frame: %1", frame.decodeError));
        return false;
    }
    if (m_globalSearchDebounceTimer.isActive()) return false;
    if (m_latestGlobalSearchSeqSent != 0
        && frame.seq != m_latestGlobalSearchSeqSent
        && !isNewerSeq(frame.seq, m_latestGlobalSearchSeqSent)) {
        m_searchFramesDroppedStale++;
        m_globalSearchSentAtMs.remove(frame.seq);
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("drop stale frame seq=%1 latestSent=%2 dropped=%3")
                    .arg(frame.seq)
                    .arg(m_latestGlobalSearchSeqSent)
                    .arg(m_searchFramesDroppedStale));
        }
        return false;
    }
    if (m_globalSearchSeq != 0
        && frame.seq != m_globalSearchSeq
        && !isNewerSeq(frame.seq, m_globalSearchSeq)) {
        m_searchFramesDroppedStale++;
        m_globalSearchSentAtMs.remove(frame.seq);
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("drop non-new frame seq=%1 current=%2 dropped=%3")
                    .arg(frame.seq)
                    .arg(m_globalSearchSeq)
                    .arg(m_searchFramesDroppedStale));
        }
        return false;
    }
    // The same query's rows again only when the library changed (#1045).
    if (frame.seq != 0 && frame.seq == m_globalSearchSeq && !frame.refresh) {
        return false;
    }

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    QElapsedTimer modelApplyTimer;
    modelApplyTimer.start();
#endif
    const int artistCount = frame.artistCount;
    const int albumCount = frame.albumCount;
    const int trackCount = frame.trackCount;
    m_globalSearchSeq = frame.seq;
    m_globalSearchTotals = frame.totals.isEmpty()
        ? QVariantList{artistCount, albumCount, trackCount} : frame.totals;
    m_globalSearchArtistCount = artistCount;
    m_globalSearchAlbumCount = albumCount;
    m_globalSearchTrackCount = trackCount;
    if (m_globalSearchModelRetained) {
        m_globalSearchModelRetained = false;
    }
    if (m_publishLegacySearchLists) {
        m_globalSearchArtistResults = std::move(frame.artistRows);
        m_globalSearchAlbumResults = std::move(frame.albumRows);
        m_globalSearchTrackResults = std::move(frame.trackRows);
    } else {
        if (!m_globalSearchArtistResults.isEmpty()) {
            m_globalSearchArtistResults.clear();
        }
        if (!m_globalSearchAlbumResults.isEmpty()) {
            m_globalSearchAlbumResults.clear();
        }
        if (!m_globalSearchTrackResults.isEmpty()) {
            m_globalSearchTrackResults.clear();
        }
    }
    // Defer the model row update to the next event-loop tick so that any
    // pending input events (keystrokes, scroll) are processed before the
    // QML delegate update runs.  If a new frame arrives before the timer
    // fires, the stored rows are overwritten and the timer is restarted,
    // giving latest-wins coalescing for free.
    m_deferredSearchSeq = frame.seq;
    m_deferredSearchRefresh = frame.refresh;
    m_deferredSearchDisplayRows = std::move(frame.displayRows);
    m_deferredSearchSuggestion = std::move(frame.suggestion);
    m_searchModelApplyTimer.start();
    m_searchFramesApplied++;

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    const qint64 modelApplyMs = modelApplyTimer.elapsed();
    const qint64 sentAtMs = m_globalSearchSentAtMs.take(frame.seq);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 latencyMs = sentAtMs > 0 ? (nowMs - sentAtMs) : -1;
    const qint64 queueDelayMs = frame.ffiPoppedAtMs > 0 ? (nowMs - frame.ffiPoppedAtMs) : -1;
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("search"),
            QStringLiteral("apply frame seq=%1 artists=%2 albums=%3 tracks=%4 latencyMs=%5 ffiPopMs=%6 decodeMs=%7 materializeMs=%8 modelApplyMs=%9 queueDelayMs=%10 workerMs=%11 coalesced=%12 coalescedUi=%13 recv=%14 applied=%15 dropped=%16 decodeErr=%17")
                .arg(frame.seq)
                .arg(artistCount)
                .arg(albumCount)
                .arg(trackCount)
                .arg(latencyMs)
                .arg(frame.ffiPopMs)
                .arg(frame.decodeMs)
                .arg(frame.materializeMs)
                .arg(modelApplyMs)
                .arg(queueDelayMs)
                .arg(frame.workerTotalMs)
                .arg(frame.coalescedInputDrops)
                .arg(frame.coalescedOutputDrops)
                .arg(m_searchFramesReceived)
                .arg(m_searchFramesApplied)
                .arg(m_searchFramesDroppedStale)
                .arg(m_searchFramesDecodeErrors));
    }
#else
    m_globalSearchSentAtMs.take(frame.seq);
#endif
    return true;
}

void BridgeClient::applyDeferredSearchDisplayRows() {
    if (m_globalSearchDebounceTimer.isActive() || m_deferredSearchSeq != m_latestGlobalSearchSeqSent) return;
    QVector<int> totals;
    for (const auto &total : std::as_const(m_globalSearchTotals)) totals.push_back(total.toInt());
    m_globalSearchSuggestion = std::move(m_deferredSearchSuggestion);
    m_deferredSearchSuggestion.clear();
    // The latest query sent, and no edit since: these are its results.
    m_globalSearchResultsQuery = m_lastGlobalSearchQuerySent;
    // Rows searched again after a library change refresh those shown of
    // the same query, which keep their place; otherwise they are new.
    const bool refresh = m_deferredSearchRefresh && m_shownGlobalSearchSeq == m_deferredSearchSeq;
    m_shownGlobalSearchSeq = m_deferredSearchSeq;
    m_globalSearchModel.presentSearchRows(
        std::move(m_deferredSearchDisplayRows), totals,
        std::any_of(m_globalSearchLimits.cbegin(), m_globalSearchLimits.cend(), [](quint32 limit) {
            return limit < static_cast<quint32>(GlobalSearchResultsModel::kMaxShownPerType);
        }),
        refresh);
    m_globalSearchBusy = false;
    emit globalSearchResultsChanged();
}

void BridgeClient::flushGlobalSearchQuery() {
    if (m_ffiBridge == nullptr) {
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("skip send: bridge unavailable"));
        }
        return;
    }
    // A query typed back to the one sent last is sent again while busy:
    // only its answer ends the search the edits started (#723).
    if (m_pendingGlobalSearchQuery == m_lastGlobalSearchQuerySent
        && m_globalSearchLimits == m_lastGlobalSearchLimitsSent && !m_globalSearchBusy) {
        if (m_profileUiEnabled) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("search"),
                QStringLiteral("skip duplicate query"));
        }
        return;
    }
    const quint32 seq = m_nextGlobalSearchSeq++;
    m_latestGlobalSearchSeqSent = seq;
    m_globalSearchSentAtMs.insert(seq, QDateTime::currentMSecsSinceEpoch());
    if (m_globalSearchSentAtMs.size() > 256) {
        m_globalSearchSentAtMs.clear();
    }
    m_lastGlobalSearchQuerySent = m_pendingGlobalSearchQuery;
    m_lastGlobalSearchLimitsSent = m_globalSearchLimits;
    const QString trimmedQuery = m_pendingGlobalSearchQuery.trimmed();
    QString preview = trimmedQuery;
    if (preview.size() > 64) {
        preview = preview.left(64) + QStringLiteral("...");
    }
    if (m_profileUiEnabled) {
        FERROUS_PROFILE_LOG_DIAGNOSTIC(
            QStringLiteral("search"),
            QStringLiteral("send query seq=%1 chars=%2 text=\"%3\"")
                .arg(seq)
                .arg(trimmedQuery.size())
                .arg(preview));
    }
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandSearchQuery(
        BinaryBridgeCodec::CmdSetSearchQuery,
        seq,
        m_pendingGlobalSearchQuery, m_globalSearchLimits));
}

void BridgeClient::processAnalysisBytes(const QByteArray &chunk) {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    QElapsedTimer analysisTimer;
    analysisTimer.start();
#endif
    if (chunk.isEmpty()) {
        return;
    }
    m_analysisBuffer += chunk;

    bool changed = false;
    [[maybe_unused]] int parsedFrames = 0;
    qsizetype readOffset = m_analysisBufferReadOffset;
    const qsizetype totalSize = m_analysisBuffer.size();
    const auto *base = reinterpret_cast<const uchar *>(m_analysisBuffer.constData());

    while ((totalSize - readOffset) >= static_cast<qsizetype>(sizeof(quint32))) {
        const auto *lenPtr = base + readOffset;
        const quint32 frameBytes = qFromLittleEndian<quint32>(lenPtr);
        if (frameBytes == 0 || frameBytes > kMaxAnalysisFrameBytes) {
            reportError(BinaryBridgeCodec::ErrorCategoryAnalysis,
                        i18nc("@info", "invalid analysis frame size: %1", frameBytes));
            m_analysisBuffer.clear();
            m_analysisBufferReadOffset = 0;
            break;
        }
        const qsizetype totalBytes = static_cast<qsizetype>(sizeof(quint32) + frameBytes);
        if ((totalSize - readOffset) < totalBytes) {
            break;
        }
        const auto *data = base + readOffset + sizeof(quint32);
        readOffset += totalBytes;

        if (frameBytes < kAnalysisFrameHeaderBytes) {
            continue;
        }
        if (data[0] != kAnalysisFrameMagic) {
            continue;
        }
        const quint32 sampleRate = qFromLittleEndian<quint32>(data + 1);
        const quint8 flags = data[5];
        const quint16 waveformLen = qFromLittleEndian<quint16>(data + 6);
        const quint32 waveformCoverageMillis = qFromLittleEndian<quint32>(data + 8);
        const quint16 rowCount = qFromLittleEndian<quint16>(data + 12);
        const quint16 binCount = qFromLittleEndian<quint16>(data + 14);
        const quint32 frameSeq = qFromLittleEndian<quint32>(data + 16);
        const quint8 channelCount = data[20];
        const quint64 waveformTrackToken = qFromLittleEndian<quint64>(data + 21);
        const qsizetype labelBytes =
            (((flags & kAnalysisFlagSpectrogram) != 0 || (flags & kAnalysisFlagReset) != 0)
                ? static_cast<qsizetype>(channelCount)
                : 0);
        const qsizetype expected = kAnalysisFrameHeaderBytes + static_cast<qsizetype>(waveformLen) + labelBytes
            + static_cast<qsizetype>(rowCount) * static_cast<qsizetype>(channelCount)
                * static_cast<qsizetype>(binCount);
        if (static_cast<qsizetype>(frameBytes) < expected) {
            continue;
        }
        parsedFrames++;
        if (m_hasAnalysisFrameSeq && !isNewerSeq(frameSeq, m_lastAnalysisFrameSeq)) {
            m_analysisDroppedFrames++;
            continue;
        }
        m_hasAnalysisFrameSeq = true;
        m_lastAnalysisFrameSeq = frameSeq;

        const uchar *cursor = data + kAnalysisFrameHeaderBytes;
        // The waveform state of a track before the one playback has told of
        // since, sent before the bridge heard of the change: not this
        // track's. Tokens grow with every track, a replay of the same file
        // too.
        if (m_currentTrackToken != 0 && waveformTrackToken != 0
            && waveformTrackToken < m_currentTrackToken) {
            continue;
        }
        if (m_waveformTrackToken != waveformTrackToken) {
            m_waveformTrackToken = waveformTrackToken;
            changed = true;
        }

        if (sampleRate > 0 && m_sampleRateHz != static_cast<int>(sampleRate)) {
            m_sampleRateHz = static_cast<int>(sampleRate);
            changed = true;
        }

        const double waveformCoverageSeconds =
            static_cast<double>(waveformCoverageMillis) / 1000.0;
        const bool waveformComplete = (flags & kAnalysisFlagWaveformComplete) != 0;
        if (std::abs(m_waveformCoverageSeconds - waveformCoverageSeconds) > 0.0001) {
            m_waveformCoverageSeconds = waveformCoverageSeconds;
            changed = true;
        }
        if (m_waveformComplete != waveformComplete) {
            m_waveformComplete = waveformComplete;
            changed = true;
        }
        const bool waveformEndsEarly = (flags & kAnalysisFlagWaveformEndsEarly) != 0;
        if (m_waveformEndsEarly != waveformEndsEarly) {
            m_waveformEndsEarly = waveformEndsEarly;
            changed = true;
        }

        if ((flags & kAnalysisFlagWaveform) != 0) {
            QByteArray peaks(reinterpret_cast<const char *>(cursor), waveformLen);
            cursor += waveformLen;
            if (m_waveformPeaksPacked != peaks) {
                m_waveformPeaksPacked = peaks;
                changed = true;
            }
        } else {
            cursor += waveformLen;
        }

        // Skip channel labels and spectrogram row data (streaming spectrogram
        // has been replaced by the precomputed worker path).
        cursor += labelBytes;
        cursor += static_cast<qsizetype>(rowCount) * static_cast<qsizetype>(channelCount)
            * static_cast<qsizetype>(binCount);
    }

    if (changed) {
        scheduleAnalysisChanged();
    }

    if (m_analysisBuffer.isEmpty()) {
        m_analysisBufferReadOffset = 0;
        return;
    }
    if (readOffset >= m_analysisBuffer.size()) {
        m_analysisBuffer.clear();
        m_analysisBufferReadOffset = 0;
        return;
    }

    if (readOffset > (64 * 1024) || readOffset > (m_analysisBuffer.size() / 2)) {
        m_analysisBuffer.remove(0, readOffset);
        m_analysisBufferReadOffset = 0;
    } else {
        m_analysisBufferReadOffset = readOffset;
    }

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        const double analysisMs = static_cast<double>(analysisTimer.nsecsElapsed()) / 1'000'000.0;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if ((analysisMs >= 3.0 || parsedFrames > 1)
            && shouldEmitUiProfileLog(nowMs, &m_lastAnalysisProfileLogMs, 200)) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("ui-prof"),
                QStringLiteral(
                    "analysis_decode ms=%1 chunk_kb=%2 parsed_frames=%3 changed=%4 dropped=%5")
                    .arg(analysisMs, 0, 'f', 2)
                    .arg(static_cast<double>(chunk.size()) / 1024.0, 0, 'f', 1)
                    .arg(parsedFrames)
                    .arg(changed ? 1 : 0)
                    .arg(static_cast<qulonglong>(m_analysisDroppedFrames)));
        }
    }
#endif
}

BridgeClient::PrecomputedDispatchStats
BridgeClient::parsePrecomputedSpectrogramFrame(const QByteArray &raw) {
    PrecomputedDispatchStats stats;
    // Frame layout (see encode_precomputed_spectrogram_chunk):
    // [0..4]   u32  payload_len
    // [4]      u8   magic = 0xA2 or 0xA3 for a pair
    // [5..13]  u64  track_token
    // [13..21] u64  generation
    // [21..23] u16  bins_per_column
    // [23..25] u16  column_count
    // [25]     u8   channel_count
    // [26..30] u32  start_column_index
    // [30..34] u32  total_columns_estimate
    // [34..38] u32  sample_rate_hz
    // [38..42] u32  hop_size
    // [42..46] f32  coverage_seconds
    // [46]     u8   complete
    // [47]     u8   buffer_reset
    // [48]     u8   clear_history
    // [49..53] u32  widget_width (the session's; 0 = unknown)
    // [53..57] u32  fft_size (a bin is sample_rate / fft_size Hz; 0 = unknown)
    // [57..65] u64  track_frames (the file's, for its sessions' ends; 0 = unknown)
    // [65..69] u32  end_column (where the session's centered view ends; 0 = unknown)
    // [69]     u8   column_placement (on a reset: 0 = in order, 1 = by column)
    // [70..78] u64  replaces_token (a hand-over: the columns of this token are
    //               track_token's from now on; 0 = none)
    // [78..82] for magic 0xA3 only: CmdSetSpectralPlot tag
    // [78..]   column_data (82.. for pairs)
    constexpr int kHeaderLen = 78;
    if (raw.size() < kHeaderLen) {
        return stats;
    }
    const auto *d = reinterpret_cast<const quint8 *>(raw.constData());

    auto readU16 = [&](int off) -> quint16 {
        quint16 v;
        memcpy(&v, d + off, 2);
        return v;
    };
    auto readU32 = [&](int off) -> quint32 {
        quint32 v;
        memcpy(&v, d + off, 4);
        return v;
    };
    auto readU64 = [&](int off) -> quint64 {
        quint64 v;
        memcpy(&v, d + off, 8);
        return v;
    };
    auto readF32 = [&](int off) -> float {
        float v;
        memcpy(&v, d + off, 4);
        return v;
    };

    // Skip the 4-byte length prefix.
    const int base = 4;
    const bool paired = d[base] == 0xA3;
    if ((!paired && d[base] != 0xA2) || (paired && raw.size() < kHeaderLen + 4)) {
        return stats;
    }
    const quint64 trackToken = readU64(base + 1);
    const quint64 generation = readU64(base + 9);
    const int bins = readU16(base + 17);
    const int columns = readU16(base + 19);
    const int channelCount = d[base + 21];
    const int startIndex = static_cast<int>(readU32(base + 22));
    const int totalEstimate = static_cast<int>(readU32(base + 26));
    const int sampleRate = static_cast<int>(readU32(base + 30));
    const int hopSize = static_cast<int>(
        std::min<quint32>(readU32(base + 34), std::numeric_limits<int>::max()));
    const float coverage = readF32(base + 38);
    const bool complete = d[base + 42] != 0;
    const bool bufferReset = d[base + 43] != 0;
    const bool clearHistory = d[base + 44] != 0;
    const int widgetWidth = static_cast<int>(
        std::min<quint32>(readU32(base + 45), std::numeric_limits<int>::max()));
    const int fftSize = static_cast<int>(
        std::min<quint32>(readU32(base + 49), std::numeric_limits<int>::max()));
    const quint64 trackFrames = readU64(base + 53);
    const int endColumn = static_cast<int>(
        std::min<quint32>(readU32(base + 61), std::numeric_limits<int>::max()));
    const bool placedByColumn = d[base + 65] != 0;
    const quint64 replacesToken = readU64(base + 66);

    // A previous plot can still have frames queued, even with the same
    // track token, channel count and stride. Reject them before creating lanes.
    const quint32 tag = paired ? readU32(kHeaderLen) : 0;
    if ((paired && (!tag || channelCount != 1 || (bins != SpectrogramItem::PairBytes && (bins || columns))))
        || (tag != m_spectralPlot && (bins || columns || !bufferReset))) {
        return stats;
    }
    const int dataOffset = kHeaderLen + (paired ? 4 : 0);
    const qint64 expectedDataLen =
        static_cast<qint64>(columns) * channelCount * bins;
    if (expectedDataLen < 0 || raw.size() - dataOffset < expectedDataLen) {
        return stats;
    }

    stats.valid = true;
    stats.bins = bins;
    stats.columns = columns;
    stats.channelCount = channelCount;
    stats.startIndex = startIndex;
    stats.totalEstimate = totalEstimate;
    stats.sampleRate = sampleRate;
    stats.hopSize = hopSize;
    stats.coverage = coverage;
    stats.complete = complete;
    stats.bufferReset = bufferReset;
    stats.clearHistory = clearHistory;
    stats.trackToken = trackToken;
    stats.generation = generation;
    stats.widgetWidth = widgetWidth;
    stats.fftSize = fftSize;
    stats.trackFrames = trackFrames;
    stats.endColumn = endColumn;
    stats.placedByColumn = placedByColumn;
    stats.replacesToken = replacesToken;
    stats.dataBytes = static_cast<qsizetype>(expectedDataLen);

    QElapsedTimer dispatchTimer;
    dispatchTimer.start();
    routePrecomputedSpectrogramFrame(
        raw.constData() + dataOffset,
        static_cast<qsizetype>(expectedDataLen),
        stats);
    stats.dispatchMs =
        static_cast<double>(dispatchTimer.nsecsElapsed()) / 1'000'000.0;
    return stats;
}

void BridgeClient::routePrecomputedSpectrogramFrame(
    const char *data,
    const qsizetype dataSize,
    const PrecomputedDispatchStats &stats) {
    if (m_spectrogramStaleGate && staleSpectrogramFrame(stats.generation)) {
        // A session from before analysis turned off: its channels, resets
        // and columns are no longer anyone's.
        return;
    }
    // With no track loaded, the queue cleared, the analysis of the track
    // it unloaded may still send columns (the backend doesn't end its
    // session): no one's, and they would draw on the pane at rest. A track
    // loaded since has a newer token, also where its first columns come
    // before its snapshot. Tokens grow with every track.
    if (m_currentTrackToken == 0 && stats.trackToken != 0 && stats.trackToken <= m_lastTrackToken) {
        return;
    }
    emit precomputedSpectrogramChannelsReady(stats.channelCount, stats.bufferReset);

    m_spectrogramRoutes.removeIf([](const SpectrogramRoute &route) {
        return route.item.isNull();
    });

    if (m_spectrogramRoutes.isEmpty()) {
        const QByteArray columnData(data, dataSize);
        emit precomputedSpectrogramChunkReady(
            columnData, stats.bins, stats.channelCount, stats.columns,
            stats.startIndex, stats.totalEstimate, stats.sampleRate, stats.hopSize,
            stats.coverage, stats.complete, stats.bufferReset, stats.clearHistory,
            stats.trackToken, stats.generation);
        return;
    }

    const QByteArray rawView = QByteArray::fromRawData(data, dataSize);
    for (const SpectrogramRoute &route : std::as_const(m_spectrogramRoutes)) {
        if (route.item.isNull()
            || route.channelIndex < 0
            || route.channelIndex >= stats.channelCount) {
            continue;
        }
        auto *item = qobject_cast<SpectrogramItem *>(route.item.data());
        if (item == nullptr) {
            continue;
        }

        item->feedPrecomputedChunk(
            rawView,
            stats.bins,
            route.channelIndex,
            stats.columns,
            stats.startIndex,
            stats.totalEstimate,
            stats.sampleRate,
            stats.hopSize,
            stats.complete,
            stats.bufferReset,
            stats.trackToken,
            stats.clearHistory,
            stats.generation,
            stats.widgetWidth,
            stats.fftSize,
            stats.trackFrames,
            stats.endColumn,
            stats.placedByColumn,
            stats.replacesToken);
    }
}

void BridgeClient::scheduleTrackIdentityChanged() {
    if (m_trackIdentityChangedPending) {
        return;
    }
    m_trackIdentityChangedPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!m_trackIdentityChangedPending) {
                return;
            }
            m_trackIdentityChangedPending = false;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            QElapsedTimer t; t.start();
#endif
            emit trackIdentityChanged();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            {
                const double ms = static_cast<double>(t.nsecsElapsed()) / 1'000'000.0;
                if (ms >= 5.0) {
                    FERROUS_SPECTROGRAM_LOGF(stderr,
                        "[ui-signal-profile] trackIdentityChanged dispatch ms=%.1f\n", ms);
                }
            }
#endif
        },
        Qt::QueuedConnection);
}

void BridgeClient::scheduleTrackMetadataChanged() {
    if (m_trackMetadataChangedPending) {
        return;
    }
    m_trackMetadataChangedPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!m_trackMetadataChangedPending) {
                return;
            }
            m_trackMetadataChangedPending = false;
            // Reset the V4 JS engine's allocation counter before emitting.
            // Without this, accumulated allocations from prior transitions
            // can push the counter past the automatic-GC threshold during
            // the binding cascade, causing 160-200 ms stalls (~1 in 10
            // transitions). The collection itself is near-zero cost because
            // there is almost no garbage at this point — we are only
            // resetting the heuristic trigger.
            if (auto *engine = qmlEngine(this)) {
                engine->collectGarbage();
            }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            QElapsedTimer t; t.start();
#endif
            emit trackMetadataChanged();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            {
                const double ms = static_cast<double>(t.nsecsElapsed()) / 1'000'000.0;
                if (ms >= 5.0) {
                    FERROUS_SPECTROGRAM_LOGF(stderr,
                        "[ui-signal-profile] trackMetadataChanged dispatch ms=%.1f\n", ms);
                }
            }
#endif
        },
        Qt::QueuedConnection);
}

void BridgeClient::scheduleSnapshotChanged() {
    m_snapshotChangedPending = true;
    if (!m_snapshotNotifyTimer.isActive()) {
        m_snapshotNotifyTimer.start();
    }
}

void BridgeClient::notifySpectrogramViewMode() {
    if (m_notifiedSpectrogramViewMode != spectrogramViewMode()) {
        m_notifiedSpectrogramViewMode = spectrogramViewMode();
        emit spectrogramViewModeChanged();
    }
}

void BridgeClient::notifySpectrogramDisplayMode() {
    // A change of the backend's is announced with the snapshot
    // notification: a snapshot from before a request of the UI's, which the
    // backend's next one corrects, does not reach the views.
    if (m_notifiedSpectrogramDisplayMode != m_spectrogramDisplayMode) {
        m_notifiedSpectrogramDisplayMode = m_spectrogramDisplayMode;
        emit spectrogramDisplayModeChanged();
    }
}

void BridgeClient::scheduleLibraryChanged() {
    m_libraryChangedPending = true;
    if (!m_snapshotNotifyTimer.isActive()) {
        m_snapshotNotifyTimer.start();
    }
}

void BridgeClient::scheduleLibraryScanChanged() {
    m_libraryScanChangedPending = true;
    if (!m_snapshotNotifyTimer.isActive()) {
        m_snapshotNotifyTimer.start();
    }
}

void BridgeClient::scheduleLastFmScrobbleChanged() {
    m_lastFmScrobbleChangedPending = true;
    if (!m_snapshotNotifyTimer.isActive()) {
        m_snapshotNotifyTimer.start();
    }
}

void BridgeClient::schedulePlaybackChanged() {
    if (m_playbackChangedPending) {
        return;
    }
    m_playbackChangedPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!m_playbackChangedPending) {
                return;
            }
            m_playbackChangedPending = false;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            QElapsedTimer t; t.start();
#endif
            emit playbackChanged();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            {
                const double ms = static_cast<double>(t.nsecsElapsed()) / 1'000'000.0;
                if (ms >= 5.0) {
                    FERROUS_SPECTROGRAM_LOGF(stderr,
                        "[ui-signal-profile] playbackChanged dispatch ms=%.1f\n", ms);
                }
            }
#endif
        },
        Qt::QueuedConnection);
}

void BridgeClient::scheduleAnalysisChanged() {
    if (m_analysisChangedPending) {
        return;
    }
    m_analysisChangedPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!m_analysisChangedPending) {
                return;
            }
            m_analysisChangedPending = false;
            emit analysisChanged();
        },
        Qt::QueuedConnection);
}

void BridgeClient::shutdownBridgeGracefully() {
    // Asked for once: the window's close and MPRIS Quit ask before the
    // destructor does, and the backend's thread ends on the first request,
    // so a second would reach a stopped backend and fail.
    if (m_ffiBridge == nullptr || m_bridgeShutdownRequested) {
        return;
    }

    m_bridgeShutdownRequested = true;
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandNoPayload(BinaryBridgeCodec::CmdShutdown));
}

QString BridgeClient::detectFileBrowserNameHeuristic() {
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower();
    if (desktop.contains(QStringLiteral("kde"))) {
        return QStringLiteral("Dolphin");
    }
    if (desktop.contains(QStringLiteral("gnome"))) {
        return QStringLiteral("Files");
    }
    if (desktop.contains(QStringLiteral("xfce"))) {
        return QStringLiteral("Thunar");
    }
    if (desktop.contains(QStringLiteral("cinnamon"))) {
        return QStringLiteral("Nemo");
    }
    if (desktop.contains(QStringLiteral("lxqt")) || desktop.contains(QStringLiteral("lxde"))) {
        return QStringLiteral("PCManFM");
    }
    return i18nc("@label generic application name", "File Manager");
}

QString BridgeClient::detectFileBrowserName() {
    auto fromDesktopId = [](const QString &desktopId) -> QString {
        const QString lowered = desktopId.trimmed().toLower();
        if (lowered.contains(QStringLiteral("dolphin"))) {
            return QStringLiteral("Dolphin");
        }
        if (lowered.contains(QStringLiteral("nautilus"))
            || lowered.contains(QStringLiteral("org.gnome.files"))) {
            return QStringLiteral("Files");
        }
        if (lowered.contains(QStringLiteral("thunar"))) {
            return QStringLiteral("Thunar");
        }
        if (lowered.contains(QStringLiteral("nemo"))) {
            return QStringLiteral("Nemo");
        }
        if (lowered.contains(QStringLiteral("pcmanfm"))) {
            return QStringLiteral("PCManFM");
        }
        if (!lowered.isEmpty()) {
            QString base = lowered;
            if (base.endsWith(QStringLiteral(".desktop"))) {
                base.chop(8);
            }
            const int slash = base.lastIndexOf('/');
            if (slash >= 0 && slash + 1 < base.size()) {
                base = base.mid(slash + 1);
            }
            if (base.startsWith(QStringLiteral("org.kde."))) {
                base = base.mid(QStringLiteral("org.kde.").size());
            } else if (base.startsWith(QStringLiteral("org.gnome."))) {
                base = base.mid(QStringLiteral("org.gnome.").size());
            }
            if (!base.isEmpty()) {
                base[0] = base[0].toUpper();
                return base;
            }
        }
        return QString{};
    };

    // This runs on a worker thread, so it can wait for a loaded machine.
    const QString detected = fromDesktopId(runQuery(
        QStringLiteral("xdg-mime"),
        {QStringLiteral("query"), QStringLiteral("default"), QStringLiteral("inode/directory")},
        2000));
    if (!detected.isEmpty()) {
        return detected;
    }
    return detectFileBrowserNameHeuristic();
}

QString BridgeClient::runQuery(const QString &program, const QStringList &arguments,
                               int timeoutMs) {
    QProcess proc;
    proc.start(program, arguments);
    if (proc.waitForFinished(timeoutMs) && proc.exitStatus() == QProcess::NormalExit) {
        return QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    }
    // Ended before it is destroyed: a QProcess destroyed while its process
    // runs kills it with a warning. A killed process ends at once, so the
    // wait for it is short; together, the query takes at most a second more
    // than its time. Killing xdg-mime, a shell script, may leave the helpers
    // it started running until they finish; they only print what they find.
    if (proc.state() != QProcess::NotRunning) {
        proc.kill();
        proc.waitForFinished(1000);
    }
    return {};
}

bool BridgeClient::openUrlInFileBrowser(const QString &path, bool containingFolder) const {
    if (path.trimmed().isEmpty()) {
        return false;
    }

    QString localPath = path.trimmed();
    const QUrl maybeUrl(localPath);
    if (maybeUrl.isValid() && maybeUrl.isLocalFile()) {
        localPath = TrackPath::fromLocalUrl(maybeUrl);
        if (localPath.startsWith(QStringLiteral("file://"))) {
            return QDesktopServices::openUrl(containingFolder
                ? maybeUrl.adjusted(QUrl::RemoveFilename) : maybeUrl);
        }
    }

    QFileInfo info(localPath);
    QString targetPath;
    if (containingFolder) {
        targetPath = info.absolutePath();
    } else if (info.isFile()) {
        targetPath = info.absolutePath();
    } else {
        targetPath = info.absoluteFilePath();
    }

    if (targetPath.isEmpty()) {
        return false;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(targetPath));
}

void BridgeClient::reportError(BinaryBridgeCodec::ErrorCategory category, const QString &message,
                               const QString &subject, BinaryBridgeCodec::ErrorSeverity severity,
                               const QString &detail, bool failedToPlay) {
    // The log keeps every error Recent Issues shows, with the system's text
    // and what it concerns.
    QString line = QStringLiteral("%1: %2").arg(
        severity == BinaryBridgeCodec::ErrorSeverityWarning ? QStringLiteral("warning")
                                                            : QStringLiteral("error"),
        message);
    if (!detail.isEmpty()) {
        line += QStringLiteral(": %1").arg(detail);
    }
    if (!subject.isEmpty()) {
        line += QStringLiteral(" (%1)").arg(subject);
    }
    logDiagnostic(errorCategoryLogName(category), line);
    emit bridgeError(message, static_cast<int>(category), static_cast<int>(severity), subject, detail,
                     failedToPlay);
}

void BridgeClient::reportUiError(int category, int severity, const QString &subject,
                                 const QString &message) {
    if (message.trimmed().isEmpty()) {
        return;
    }
    const auto knownCategory = category >= 0 && category <= BinaryBridgeCodec::ErrorCategoryLast
        ? static_cast<BinaryBridgeCodec::ErrorCategory>(category)
        : BinaryBridgeCodec::ErrorCategorySystem;
    reportError(knownCategory, message, subject,
                severity == BinaryBridgeCodec::ErrorSeverityWarning
                    ? BinaryBridgeCodec::ErrorSeverityWarning
                    : BinaryBridgeCodec::ErrorSeverityError);
}

bool BridgeClient::sendBinaryCommand(const QByteArray &payload) {
    if (payload.isEmpty()) {
        // Encoders return nothing for a command over the bound.
        reportError(BinaryBridgeCodec::ErrorCategorySystem,
                    i18nc("@info",
                          "Command not sent: it is over the %1 MiB the backend "
                          "takes in one command.",
                          BinaryBridgeCodec::kMaxCommandPayloadBytes / (1024 * 1024)));
        return false;
    }
    if (m_sendCommandOverride) {
        return m_sendCommandOverride(payload);
    }
    if (m_ffiBridge == nullptr) {
        reportCommandNotSent(payload, i18nc("@info", "bridge is not initialized"));
        return false;
    }
    const auto *ptr = reinterpret_cast<const std::uint8_t *>(payload.constData());
    if (!ferrous_ffi_bridge_send_binary(m_ffiBridge, ptr, static_cast<std::size_t>(payload.size()))) {
        logDiagnostic(
            QStringLiteral("bridge"),
            QStringLiteral("failed to send command bytes=%1").arg(payload.size()));
        reportCommandNotSent(payload, i18nc("@info", "failed to send command to in-process bridge"));
        return false;
    }
    return true;
}

void BridgeClient::reportCommandNotSent(const QByteArray &payload, const QString &message) {
    if (!m_backendFailure.isEmpty()) {
        // Recent Issues and the status bar already say the backend has
        // stopped, and why; each command after it, most of them sent by the
        // window on its own as it lays out, would only repeat that.
        logDiagnostic(QStringLiteral("bridge"),
                      QStringLiteral("command not sent: the backend has stopped (bytes=%1)")
                          .arg(payload.size()));
        return;
    }
    reportError(BinaryBridgeCodec::ErrorCategorySystem, message);
}

void BridgeClient::sendLibraryRootCommand(quint16 cmdId, const QString &path) {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandString(cmdId, path));
}

void BridgeClient::sendLibraryRootCommand(quint16 cmdId, const QString &path, const QString &name) {
    sendBinaryCommand(BinaryBridgeCodec::encodeCommandStringPair(cmdId, path, name));
}

void BridgeClient::applyLibraryTreeFrame(int version,
                                         const QByteArray &treeBytes,
                                         const BinaryBridgeCodec::DecodedLibraryView &view) {
    // The view state the tree was built with is the library pane's before
    // the tree reaches it: with the first tree, the sections open at the
    // last close and the place the pane was at (#990).
    bool revealRequested = false;
    if (view.present) {
        m_libraryViewStateAvailable = true;
        m_libraryExpandedKeys = view.expandedKeys;
        m_libraryViewSelectionKey = view.selectionKey;
        m_libraryViewAnchorKey = view.anchorKey;
        m_libraryViewAnchorOffset = view.anchorOffset;
        revealRequested = m_libraryRevealGeneration != view.revealGeneration;
        m_libraryRevealGeneration = view.revealGeneration;
    }
    m_libraryTreeBinary = treeBytes;
    m_libraryVersion = version;
    scheduleLibraryChanged();

    m_libraryAlbums.clear();
    m_libraryAlbumArtists.clear();
    m_libraryAlbumNames.clear();
    m_libraryAlbumCoverPaths.clear();
    m_libraryAlbumTrackPaths.clear();

    emit libraryTreeFrameReceived(version, treeBytes);
    // Show in Library asks for its row once the tree that has it is being
    // applied: in the tree before, as an empty one at startup, the reveal
    // would end without the row.
    if (revealRequested) {
        emit libraryRevealRequested(m_libraryExpandedKeys, m_libraryViewSelectionKey);
    }
}

bool BridgeClient::processBinarySnapshot(const BinaryBridgeCodec::DecodedSnapshot &snapshot,
                                         PreparedQueueRows *preparedRows) {
    if (snapshot.hasStopped) {
        if (m_connected) {
            m_connected = false;
            emit connectedChanged();
        }
        // The backend stops on its own only when something went wrong. Its
        // reason comes with the stop, unless it ended without a chance to give one.
        if (!m_bridgeShutdownRequested) {
            const QString reason = snapshot.errorMessage.trimmed();
            setBackendFailure(reason.isEmpty()
                    ? i18nc("@info", "The playback engine stopped unexpectedly. "
                                     "Restart Ferrous to continue.")
                    : reason);
        }
        return false;
    }

    if (snapshot.sectionMask & BinaryBridgeCodec::SectionPlaylistSaved) {
        const QString path = std::exchange(m_playlistDestination, {});
        const bool saved = snapshot.playlistResult == BinaryBridgeCodec::PlaylistSaved;
        if (!saved) {
            const QString message = snapshot.playlistResult == BinaryBridgeCodec::PlaylistQueueChanged
                ? i18nc("@info", "The queue changed before the playlist could be saved. Try again.")
                : i18nc("@info", "Couldn't save the playlist.");
            reportError(BinaryBridgeCodec::ErrorCategorySystem, message, path,
                        BinaryBridgeCodec::ErrorSeverityError, snapshot.playlistDetail);
        }
        emit savingPlaylistChanged();
        return false;
    }

    if (snapshot.queueSearch.present) {
        applyQueueSearchResults(snapshot.queueSearch);
        return false;
    }

    if (snapshot.hasStateSaved) {
        emit stateSaveFinished(snapshot.stateSaveRequestId, snapshot.stateSaved,
                               snapshot.stateSaved
                                   ? QVariantMap()
                                   : quitSaveFailureMap(snapshot.stateSaveSubjects,
                                                        snapshot.stateSaveReasons,
                                                        snapshot.stateSaveDetail));
        return false;
    }

    if (snapshot.hasWindowLayout) {
        QList<QRect> screens;
        for (const QScreen *screen : QGuiApplication::screens()) {
            screens.push_back(screen->availableGeometry());
        }
        m_savedWindowLayout = windowLayoutMap(snapshot.windowLayout, screens);
        m_hasSavedWindowLayout = true;
        // Before the window is shown, so the queue opens with its widths;
        // they are what the settings had before any the UI sends.
        applyBackendQueueColumnWidths(snapshot.windowLayoutQueueColumns, 0);
        // So that no default shortcut the user changed works meanwhile.
        applyBackendKeyboardShortcuts(snapshot.windowLayoutKeyboardShortcuts, 0);
        emit savedWindowLayoutRead();
        return false;
    }

    if (!snapshot.errorMessage.trimmed().isEmpty()) {
        reportError(static_cast<BinaryBridgeCodec::ErrorCategory>(snapshot.errorCategory),
                    translatedFileProblem(snapshot.errorMessage), snapshot.errorSubject,
                    static_cast<BinaryBridgeCodec::ErrorSeverity>(snapshot.errorSeverity),
                    snapshot.errorDetail, snapshot.errorFailedToPlay);
        return false;
    }

    if (!snapshot.playback.present
        && !snapshot.queue.present
        && !snapshot.library.present
        && !snapshot.metadata.present
        && !snapshot.settings.present
        && !snapshot.lastfm.present
        && !snapshot.queueUndo.present
        && !snapshot.playNext.present) {
        return false;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool profileSnapshot = m_profileUiEnabled;
    QElapsedTimer snapshotProfileTimer;
    qint64 snapshotProfileMarkNs = 0;
    double snapshotPlaybackMs = 0.0;
    double snapshotQueueMs = 0.0;
    double snapshotTrackMs = 0.0;
    double snapshotSettingsMs = 0.0;
    double snapshotLastFmMs = 0.0;
    double snapshotLibraryMs = 0.0;
    if (profileSnapshot) {
        snapshotProfileTimer.start();
    }
    const auto finishSnapshotSection = [&](double &slot) {
        if (!profileSnapshot) {
            return;
        }
        const qint64 nowNs = snapshotProfileTimer.nsecsElapsed();
        slot += static_cast<double>(nowNs - snapshotProfileMarkNs) / 1000000.0;
        snapshotProfileMarkNs = nowNs;
    };

    const QString nextState = playbackStateText(snapshot.playback.state, m_playbackState);
    const bool isStopped = nextState == QStringLiteral("Stopped");
    const double pos = snapshot.playback.positionSeconds;
    const double dur = snapshot.playback.present ? snapshot.playback.durationSeconds : m_durationSeconds;
    const int repeatMode = std::clamp(snapshot.playback.present ? snapshot.playback.repeatMode : m_repeatMode, 0, 2);
    const bool shuffleEnabled = snapshot.playback.present ? snapshot.playback.shuffleEnabled : m_shuffleEnabled;
    // The engine reports no current track only once its queue is empty: a
    // stop keeps the track current. Nothing current, then, also while
    // stopped, so that Stop then Clear leaves "Nothing playing" rather than
    // the stopped track (otherwise the track's path, and with it its text,
    // outlived the queue).
    const QString currentPath = snapshot.playback.present ? snapshot.playback.currentPath : m_currentTrackPath;
    int playing = snapshot.playback.present ? snapshot.playback.currentQueueIndex : m_playingQueueIndex;

    // A delta applies only to the rows of the revision it builds on.
    const BinaryBridgeCodec::DecodedQueue &queue = snapshot.queue;
    const bool queueFits = queue.present
        && (queue.kind == BinaryBridgeCodec::QueueFull
            || (queue.kind == BinaryBridgeCodec::QueueDelta && m_queueRevision != 0
                && queue.baseRevision == m_queueRevision));
    const int selected = queueFits && queue.selectionSerial >= m_queueSelectionsSent
        ? queue.selectedIndex
        : m_selectedQueueIndex;

    const QString metadataSourcePath = snapshot.metadata.present ? snapshot.metadata.sourcePath : QString{};
    const QString metadataCoverPath = snapshot.metadata.present ? snapshot.metadata.coverPath : QString{};
    const QString metadataGenre = snapshot.metadata.present ? snapshot.metadata.genre : QString{};
    const int metadataYear = snapshot.metadata.present
        ? snapshot.metadata.year
        : std::numeric_limits<int>::min();
    const int metadataTrackNumber = snapshot.metadata.present ? snapshot.metadata.trackNumber : 0;
    const QString metadataFormatLabel =
        snapshot.metadata.present ? snapshot.metadata.formatLabel : QString{};
    const int metadataChannels = snapshot.metadata.present ? snapshot.metadata.channels : 0;
    const int metadataSampleRateHz = snapshot.metadata.present ? snapshot.metadata.sampleRateHz : 0;
    const int metadataBitDepth = snapshot.metadata.present ? snapshot.metadata.bitDepth : 0;
    const int metadataCurrentBitrateKbps = snapshot.metadata.present
        ? (snapshot.metadata.currentBitrateKbps > 0
            ? snapshot.metadata.currentBitrateKbps
            : snapshot.metadata.bitrateKbps)
        : 0;
    QString metadataCoverUrl;
    if (!metadataCoverPath.trimmed().isEmpty() && metadataSourcePath == currentPath) {
        metadataCoverUrl = searchCoverUrlFast(metadataCoverPath, snapshot.metadata.coverStamp);
    }

    bool changed = false;
    bool playbackSignalChanged = false;
    bool trackIdentitySignalChanged = false;
    bool trackMetadataSignalChanged = false;
    bool snapshotSignalChanged = false;
    bool queueSignalChanged = false;
    bool librarySignalChanged = false;
    bool libraryScanSignalChanged = false;
    const bool currentPathChanged = m_currentTrackPath != currentPath;
    const bool trackTokenChanged = snapshot.playback.present
        && snapshot.playback.trackToken != m_currentTrackToken;
    const bool playbackTrackChanged = snapshot.playback.present
        && (currentPathChanged || trackTokenChanged)
        && !currentPath.isEmpty();
    if (snapshot.playback.present) {
        if (m_audioTrack != snapshot.playback.audioTrack) {
            m_audioTrack = snapshot.playback.audioTrack;
            changed = true;
            trackIdentitySignalChanged = true;
        }
        m_currentTrackToken = snapshot.playback.trackToken;
        m_lastTrackToken = std::max(m_lastTrackToken, m_currentTrackToken);
        // The waveform state held may be this track's, or no longer be
        // (analysisIsCurrentTrack).
        if (trackTokenChanged && m_waveformTrackToken != 0) {
            scheduleAnalysisChanged();
        }
    }
    const QString previousPlaybackState = m_playbackState;
    const QString previousTrackPath = m_currentTrackPath;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    const int previousPlayingIndex = m_playingQueueIndex;
#endif

    // A stopped transport or new track ends a pending seek: the engine drops
    // it, and the snapshot describes playback after it.
    const bool stoppedTransition = snapshot.playback.present && isStopped
        && previousPlaybackState != nextState;
    if (stoppedTransition || playbackTrackChanged) {
        m_pendingSeek = false;
        m_pendingSeekTargetSeconds = 0.0;
        playbackSignalChanged = true;
    }

    if (snapshot.queue.present && !m_loggedStartupQueuePresent) {
        logDiagnostic(
            QStringLiteral("session"),
            QStringLiteral("startup queue snapshot present len=%1 selected=%2 unknownDur=%3")
                .arg(snapshot.queue.len)
                .arg(snapshot.queue.selectedIndex)
                .arg(snapshot.queue.unknownDurationCount));
        m_loggedStartupQueuePresent = true;
    } else if (!snapshot.queue.present
        && !m_loggedStartupQueueMissing
        && m_queueLength == 0
        && (snapshot.library.present || snapshot.playback.present))
    {
        logDiagnostic(
            QStringLiteral("session"),
            QStringLiteral("startup snapshot omitted queue libraryTracks=%1 playbackPresent=%2")
                .arg(snapshot.library.present ? snapshot.library.trackCount : -1)
                .arg(snapshot.playback.present ? 1 : 0));
        m_loggedStartupQueueMissing = true;
    }

    if (m_playbackState != nextState) {
        m_playbackState = nextState;
        changed = true;
        playbackSignalChanged = true;
    }

    // The engine is done with the pending seek: this snapshot shows where it
    // landed, or where playback is if it did not land.
    bool seekFinished = false;
    if (m_pendingSeek && snapshot.playback.present
        && snapshot.playback.seekSerial >= m_pendingSeekSerial) {
        m_pendingSeek = false;
        seekFinished = true;
    }
    // A seek landed, and no newer seek waits: the incoming position is
    // where it landed. A stop or a new track replaces it.
    const bool newSeekLanding = snapshot.playback.present
        && snapshot.playback.seekLandedSerial > m_seekLandedSerial;
    if (snapshot.playback.present) {
        m_seekLandedSerial = snapshot.playback.seekLandedSerial;
    }
    const bool reportSeekLanding = newSeekLanding && !m_pendingSeek && !isStopped
        && !stoppedTransition && !playbackTrackChanged;

    if (snapshot.playback.present) {
        const bool scrub = snapshot.playback.scrubId != 0;
        // A new gesture jumps to the press. Its final paused report can
        // correct a little extrapolation without starting another seek.
        const bool scrubStarted = scrub && m_activeScrub != snapshot.playback.scrubId;
        const bool wasScrubbing = scrubbing();
        m_activeScrub = snapshot.playback.scrubId;
        if (scrub != wasScrubbing) {
            emit scrubbingChanged();
        }
        if (m_pendingSeek && !scrub) {
            // Describes playback before the pending seek, whose target the
            // clock holds.
            m_playbackClock->setDurationSeconds(dur);
        } else {
            PlaybackSample sample;
            sample.positionSeconds = pos;
            sample.sampledAtNs = snapshot.playback.positionSampledAtNs;
            sample.advancing = snapshot.playback.positionAdvancing && !isStopped;
            sample.durationSeconds = dur;
            sample.trackToken = snapshot.playback.trackToken;
            sample.scrubbing = scrub;
            sample.scrubRate = snapshot.playback.scrubRate;
            m_playbackClock->applySample(
                sample,
                scrubStarted || stoppedTransition || playbackTrackChanged || seekFinished || reportSeekLanding);
            changed = true;
        }
    }
    if (reportSeekLanding) {
        emit seekLanded(pos);
    }

    const QString durText = formatLength(dur);
    if (m_durationText != durText) {
        m_durationText = durText;
        changed = true;
        playbackSignalChanged = true;
    }
    if (!qFuzzyCompare(m_durationSeconds + 1.0, dur + 1.0)) {
        m_durationSeconds = dur;
        changed = true;
        playbackSignalChanged = true;
    }

    if (m_repeatMode != repeatMode) {
        m_repeatMode = repeatMode;
        changed = true;
        snapshotSignalChanged = true;
    }
    if (snapshot.playback.present && m_stopAfterCurrent != snapshot.playback.stopAfterCurrent) {
        // The check and the indicator clear with the playback state.
        m_stopAfterCurrent = snapshot.playback.stopAfterCurrent;
        changed = true;
        playbackSignalChanged = true;
    }
    if (m_shuffleEnabled != shuffleEnabled) {
        m_shuffleEnabled = shuffleEnabled;
        changed = true;
        snapshotSignalChanged = true;
    }

    // Uses playbackSignalChanged (not snapshotSignalChanged like shuffleEnabled)
    // because the QML imperative mute sync handler connects to onPlaybackChanged.
    const quint64 mutedMask = snapshot.playback.present
        ? snapshot.playback.mutedChannelsMask
        : m_mutedChannelsMask;
    if (m_mutedChannelsMask != mutedMask) {
        m_mutedChannelsMask = mutedMask;
        changed = true;
        playbackSignalChanged = true;
    }

    if (snapshot.playback.present && (m_channelPans != snapshot.playback.channelPans
                                      || m_panChannels != snapshot.playback.panChannels)) {
        m_panChannels = snapshot.playback.panChannels;
        m_channelPans = snapshot.playback.channelPans;
        changed = true;
        Q_EMIT channelPansChanged();
    }

    if (snapshot.playback.present && m_channelLevels != snapshot.playback.channelLevels) {
        m_channelLevels = snapshot.playback.channelLevels;
        changed = true;
        Q_EMIT channelLevelsChanged();
    }

    const quint64 soloedMask = snapshot.playback.present
        ? snapshot.playback.soloedChannelsMask
        : m_soloedChannelsMask;
    if (m_soloedChannelsMask != soloedMask) {
        m_soloedChannelsMask = soloedMask;
        changed = true;
        playbackSignalChanged = true;
    }

    // The gain of the current track only: a report for another track is
    // none for this one.
    if (snapshot.playback.present) {
        const auto &playback = snapshot.playback;
        const bool current = playback.replayGainSource != BinaryBridgeCodec::ReplayGainSourceNone
            && playback.replayGainTrackToken == playback.trackToken;
        const int source = current ? playback.replayGainSource
                                   : int(BinaryBridgeCodec::ReplayGainSourceNone);
        const double sourceDb = current ? playback.replayGainDb : 0.0;
        const double preampDb = current ? playback.replayGainPreampDb : 0.0;
        const double appliedDb = current ? playback.replayGainAppliedDb : 0.0;
        const bool peakLimited = current && playback.replayGainPeakLimited;
        const int autoChoice = current ? playback.replayGainAuto
                                       : int(BinaryBridgeCodec::ReplayGainChoiceNone);
        if (m_replayGainSource != source || m_replayGainSourceDb != sourceDb
            || m_replayGainAppliedPreampDb != preampDb || m_replayGainAppliedDb != appliedDb
            || m_replayGainPeakLimited != peakLimited || m_replayGainAuto != autoChoice) {
            m_replayGainSource = source;
            m_replayGainSourceDb = sourceDb;
            m_replayGainAppliedPreampDb = preampDb;
            m_replayGainAppliedDb = appliedDb;
            m_replayGainPeakLimited = peakLimited;
            m_replayGainAuto = autoChoice;
            changed = true;
            playbackSignalChanged = true;
        }
    }

    // The backend's volume, once it has taken every volume request sent to
    // it: until then, the latest request shows.
    if (snapshot.settings.present && snapshot.settings.hasVolumeRequestsTaken) {
        m_volumeRequestsTaken = snapshot.settings.volumeRequestsTaken;
    }
    const bool volumeRequestsTaken = !snapshot.settings.hasVolumeRequestsTaken
        || snapshot.settings.volumeRequestsTaken >= m_volumeRequestsSent;
    const double settingsVolume = snapshot.settings.present && volumeRequestsTaken
        ? static_cast<double>(snapshot.settings.volume)
        : m_volume;
    if (std::abs(m_volume - settingsVolume) > 0.0005) {
        m_volume = settingsVolume;
        changed = true;
        snapshotSignalChanged = true;
        emit volumeChanged();
    }

    finishSnapshotSection(snapshotPlaybackMs);

    // The selection the rows come with is in place before the rows change,
    // so handlers of the row signals see it.
    if (m_selectedQueueIndex != selected) {
        m_selectedQueueIndex = selected;
        changed = true;
        snapshotSignalChanged = true;
    }

    const QVector<int> playNextBefore = m_queueRowsModel.playNextRows();
    if (queue.present && !queueFits) {
        requestQueueResync();
    } else if (queueFits) {
        // As the transport and the rows write a time: "1:49", "1:05:52",
        // with no leading zero on the minutes; and, while a queued track's
        // length is unknown (one that can't be read never gets one), a
        // floor in words, not "01:49+?".
        QString nextQueueDurationText = formatLength(queue.totalDurationSeconds);
        if (nextQueueDurationText.size() > 2 && nextQueueDurationText.at(0) == QLatin1Char('0')
            && nextQueueDurationText.at(1).isDigit() && nextQueueDurationText.at(2) == QLatin1Char(':')) {
            nextQueueDurationText.remove(0, 1);
        }
        if (std::max(0, queue.unknownDurationCount) > 0) {
            nextQueueDurationText =
                i18nc("@info queue total duration when some tracks' lengths are unknown", "at least %1",
                      nextQueueDurationText);
        }
        if (m_queueDurationText != nextQueueDurationText) {
            m_queueDurationText = nextQueueDurationText;
            changed = true;
            snapshotSignalChanged = true;
            queueSignalChanged = true;
        }

        const int previousLength = m_queueLength;
        const quint64 previousRevision = m_queueRevision;
        if (applyQueueRows(queue, preparedRows)) {
            m_queueRevision = queue.revision;
            if (queue.kind == BinaryBridgeCodec::QueueFull) {
                m_queueResyncRequested = false;
            }
        } else {
            // The rows match no revision now; the whole queue replaces them.
            m_queueRevision = 0;
            requestQueueResync();
        }
        if (m_queueRevision != previousRevision) {
            // A whole queue is new rows, also where they show as before:
            // the results named the rows it replaced.
            if (queue.kind == BinaryBridgeCodec::QueueFull) {
                m_queueSearchModel.clear();
                setQueueSearchResultsQuery(QString());
                setQueueSearchBusy(!m_queueSearchQuery.isEmpty());
            }
            refreshQueueSearch();
        }
        if (m_queueLength != previousLength || queue.kind == BinaryBridgeCodec::QueueFull
            || !queue.ops.isEmpty()) {
            changed = true;
            snapshotSignalChanged = true;
        }
        if (m_queueLength != previousLength) {
            queueSignalChanged = true;
        }
    }
    if (snapshot.playNext.present) {
        // The marks name the rows of the revision they come with. Rows of
        // another, while the whole queue is on its way, show none.
        m_queueRowsModel.setPlayNext(snapshot.playNext.revision == m_queueRevision
                                         ? snapshot.playNext.rows
                                         : QVector<int>{});
    }
    if (m_queueRowsModel.playNextRows() != playNextBefore) {
        changed = true;
        emit playNextChanged();
    }
    finishSnapshotSection(snapshotQueueMs);

    if (currentPathChanged) {
        m_currentTrackPath = currentPath;
        changed = true;
        trackIdentitySignalChanged = true;
    }
    if (snapshot.playback.present && m_currentPlaySerial != snapshot.playback.playSerial) {
        m_currentPlaySerial = snapshot.playback.playSerial;
        changed = true;
        trackIdentitySignalChanged = true;
    }

    // The playing row holds the current track. An index the engine sent
    // before a queue edit reached it can name another row, which neither
    // shows the mark nor gives the transport its length.
    const QueueRowData *indexedRow = m_queueRowsModel.rowAt(playing);
    if (indexedRow != nullptr && indexedRow->path != currentPath) {
        playing = -1;
    }
    if (playing < 0 && !currentPath.isEmpty() && m_queueLength > 0) {
        playing = queuePathFirstIndex(currentPath);
    }
    if (m_playingQueueIndex != playing) {
        m_playingQueueIndex = playing;
        changed = true;
        trackIdentitySignalChanged = true;
        // The rows applied above are drawn at the next frame, and they read
        // the playing row as they are made: told before that frame.
        queueSignalChanged = true;
    }
    const QueueRowData *playingRow = m_queueRowsModel.rowAt(playing);
    const QString playingLengthText = playingRow != nullptr && !currentPath.isEmpty()
        ? playingRow->lengthText
        : QString{};
    if (m_playingQueueLengthText != playingLengthText) {
        m_playingQueueLengthText = playingLengthText;
        changed = true;
        snapshotSignalChanged = true;
        queueSignalChanged = true;
    }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileUiEnabled) {
        if (previousPlaybackState != m_playbackState) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("ui-prof"),
                QStringLiteral(
                    "playback_state_change from=%1 to=%2 current_path=%3 previous_path=%4 playing_index=%5 selected_index=%6 queue_length=%7")
                    .arg(previousPlaybackState)
                    .arg(m_playbackState)
                    .arg(playbackLogPathField(m_currentTrackPath))
                    .arg(playbackLogPathField(previousTrackPath))
                    .arg(m_playingQueueIndex)
                    .arg(m_selectedQueueIndex)
                    .arg(m_queueLength));
        }
        if (currentPathChanged) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("ui-prof"),
                QStringLiteral(
                    "playback_track_change from=%1 to=%2 state=%3 previous_playing_index=%4 playing_index=%5 selected_index=%6 queue_length=%7")
                    .arg(playbackLogPathField(previousTrackPath))
                    .arg(playbackLogPathField(m_currentTrackPath))
                    .arg(m_playbackState)
                    .arg(previousPlayingIndex)
                    .arg(m_playingQueueIndex)
                    .arg(m_selectedQueueIndex)
                    .arg(m_queueLength));
        }
    }
#endif

    // The track's text: its title, artist, album, genre, year and number,
    // which change as one set. The set describes m_currentTrackTextPath:
    // the current track once its queue row or its metadata tells it, and
    // until then the track before, whose set stays whole rather than give
    // way to a file name and blanks that the next moment replaces, as the
    // cover waits too. A stop, or no track, ends the wait.
    const bool textIsCurrentTracks = !currentPath.isEmpty() && m_currentTrackTextPath == currentPath;
    QString nextTrackTextPath = currentPath.isEmpty() ? QString{} : m_currentTrackTextPath;
    QString nextTrackTitle = currentPath.isEmpty() ? QString{} : m_currentTrackTitle;
    QString nextTrackArtist = currentPath.isEmpty() ? QString{} : m_currentTrackArtist;
    QString nextTrackAlbum = currentPath.isEmpty() ? QString{} : m_currentTrackAlbum;
    // Only the current track's file metadata carries the album artist.
    QString nextTrackAlbumArtist = currentPath.isEmpty() || currentPathChanged
        ? QString{} : m_currentTrackAlbumArtist;
    QString nextTrackGenre = currentPath.isEmpty() ? QString{} : m_currentTrackGenre;
    QVariant nextTrackYear = currentPath.isEmpty() ? QVariant{} : m_currentTrackYear;
    int nextTrackNumber = currentPath.isEmpty() ? 0 : m_currentTrackNumber;
    // The backend counts the album for the number in the metadata, so the
    // total belongs to the current track's metadata alone; it goes with the
    // number it is shown with.
    int nextTrackTotal = currentPath.isEmpty() ? 0 : m_currentTrackTotal;
    const bool metadataMatchesCurrentPath =
        !currentPath.isEmpty() && snapshot.metadata.present && metadataSourcePath == currentPath;
    QString nextTrackFormatLabel = currentPath.isEmpty()
        ? QString{}
        : (metadataMatchesCurrentPath
            ? formatLabelFromPath(currentPath)
            : m_currentTrackFormatLabel);
    int nextTrackChannels = currentPath.isEmpty() || currentPathChanged ? 0 : m_currentTrackChannels;
    QStringList nextChannelLabels = currentPath.isEmpty() || currentPathChanged
        ? QStringList{} : m_currentTrackChannelLabels;
    // The tree rows the backend names for the track the metadata describes;
    // a library change can move the track, so they follow every section.
    QStringList nextTrackTreeKeys = currentPath.isEmpty() || currentPathChanged
        ? QStringList{} : m_currentTrackTreeKeys;
    QString nextTrackLibraryPath = currentPath.isEmpty() || currentPathChanged
        ? QString{} : m_currentTrackLibraryPath;
    int nextTrackSampleRateHz = currentPath.isEmpty() ? 0 : m_currentTrackSampleRateHz;
    int nextTrackBitDepth = currentPath.isEmpty() ? 0 : m_currentTrackBitDepth;
    int nextTrackCurrentBitrateKbps = currentPath.isEmpty() ? 0 : m_currentTrackCurrentBitrateKbps;
    QString queueTrackCover;
    if (!metadataMatchesCurrentPath && !currentPath.isEmpty() && nextTrackFormatLabel.isEmpty()) {
        nextTrackFormatLabel = formatLabelFromPath(currentPath);
    }
    if (!currentPath.isEmpty()) {
        // The current track's queue row: the row at the playing index
        // only when it holds the track, as a row that lags the queue holds
        // another.
        const QueueRowData *row = m_queueRowsModel.rowAt(playing);
        if (row == nullptr || row->path != currentPath) {
            row = m_queueLength > 0 ? m_queueRowsModel.rowAt(queuePathFirstIndex(currentPath)) : nullptr;
        }
        if (row != nullptr) {
            queueTrackCover = searchCoverUrlFast(row->coverPath, row->coverStamp);
        }
        const int unknownYear = std::numeric_limits<int>::min();

        if (metadataMatchesCurrentPath) {
            // The track's own metadata gives the whole set: a field it
            // lacks is empty, or what the track's queue row has.
            const auto field = [](const QString &metadataValue, const QString &rowValue) {
                return metadataValue.trimmed().isEmpty() ? rowValue : metadataValue;
            };
            nextTrackTitle = field(snapshot.metadata.title, row ? row->title : QString{});
            nextTrackArtist = field(snapshot.metadata.artist, row ? row->artist : QString{});
            nextTrackAlbum = field(snapshot.metadata.album, row ? row->album : QString{});
            nextTrackGenre = field(metadataGenre, row ? row->genre : QString{});
            const int year = metadataYear != unknownYear ? metadataYear : (row ? row->year : unknownYear);
            nextTrackYear = year != unknownYear ? QVariant(year) : QVariant{};
            nextTrackNumber = metadataTrackNumber > 0 ? metadataTrackNumber : (row ? row->trackNumber : 0);
            nextTrackTextPath = currentPath;
        } else if (row != nullptr && textIsCurrentTracks) {
            // The track's own set already: its row keeps the year and the
            // number the metadata gave when it has none.
            nextTrackTitle = row->title;
            nextTrackArtist = row->artist;
            nextTrackAlbum = row->album;
            nextTrackGenre = row->genre;
            if (row->year != unknownYear) {
                nextTrackYear = row->year;
            }
            if (row->trackNumber > 0) {
                nextTrackNumber = row->trackNumber;
            }
        } else if (row != nullptr) {
            // The track's row replaces the set of the track before whole.
            nextTrackTitle = row->title;
            nextTrackArtist = row->artist;
            nextTrackAlbum = row->album;
            nextTrackGenre = row->genre;
            nextTrackYear = row->year != unknownYear ? QVariant(row->year) : QVariant{};
            nextTrackNumber = row->trackNumber;
            nextTrackTotal = 0;
            nextTrackTextPath = currentPath;
        } else if (isStopped && !textIsCurrentTracks) {
            // Stopped, nothing more will tell the track's set.
            nextTrackTitle.clear();
            nextTrackArtist.clear();
            nextTrackAlbum.clear();
            nextTrackGenre.clear();
            nextTrackYear = QVariant{};
            nextTrackNumber = 0;
            nextTrackTotal = 0;
            nextTrackTextPath = currentPath;
        }

        if (nextTrackTextPath == currentPath && nextTrackTitle.trimmed().isEmpty()) {
            const QFileInfo info(currentPath);
            const QString fallbackTitle = info.fileName();
            nextTrackTitle = fallbackTitle.isEmpty() ? currentPath : fallbackTitle;
        }
    }
    if (metadataMatchesCurrentPath) {
        nextTrackAlbumArtist = snapshot.metadata.albumArtist;
        if (!metadataFormatLabel.trimmed().isEmpty()) {
            nextTrackFormatLabel = metadataFormatLabel;
        }
        nextTrackChannels = metadataChannels;
        nextChannelLabels = snapshot.metadata.channelLabels;
        nextTrackTreeKeys = snapshot.metadata.treeKeys;
        nextTrackLibraryPath = snapshot.metadata.libraryPath;
        nextTrackTotal = metadataTrackNumber > 0 ? snapshot.metadata.trackTotal : 0;
        nextTrackSampleRateHz = metadataSampleRateHz;
        nextTrackBitDepth = metadataBitDepth;
        nextTrackCurrentBitrateKbps = metadataCurrentBitrateKbps;
    }
    // The text describing another track is a change of the text, also when
    // the two tracks' text reads the same.
    if (m_currentTrackTextPath != nextTrackTextPath) {
        m_currentTrackTextPath = nextTrackTextPath;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackTitle != nextTrackTitle) {
        m_currentTrackTitle = nextTrackTitle;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackArtist != nextTrackArtist) {
        m_currentTrackArtist = nextTrackArtist;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackAlbum != nextTrackAlbum) {
        m_currentTrackAlbum = nextTrackAlbum;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackAlbumArtist != nextTrackAlbumArtist) {
        m_currentTrackAlbumArtist = nextTrackAlbumArtist;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackGenre != nextTrackGenre) {
        m_currentTrackGenre = nextTrackGenre;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackYear != nextTrackYear) {
        m_currentTrackYear = nextTrackYear;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackNumber != nextTrackNumber) {
        m_currentTrackNumber = nextTrackNumber;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (nextTrackTotal < nextTrackNumber || nextTrackNumber <= 0) {
        nextTrackTotal = 0;
    }
    if (m_currentTrackTotal != nextTrackTotal) {
        m_currentTrackTotal = nextTrackTotal;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (metadataMatchesCurrentPath || trackTokenChanged || currentPathChanged) {
        QVariantList tracks;
        if (metadataMatchesCurrentPath) {
            for (const auto &entry : snapshot.metadata.audioTracks) {
                QVariantMap track = entry.toMap();
                const QString code = track.value(QStringLiteral("language")).toString();
                const auto language = QLocale::codeToLanguage(code);
                const QString name = language == QLocale::AnyLanguage || language == QLocale::C
                    ? QString{} : QLocale::languageToString(language);
                track.insert(QStringLiteral("language"), name);
                track.insert(QStringLiteral("layout"),
                             channelLayoutText(track.value(QStringLiteral("channels")).toInt(), {}));
                tracks.append(track);
            }
        }
        if (m_audioTracks != tracks) {
            m_audioTracks = tracks;
            changed = true;
            trackMetadataSignalChanged = true;
        }
    }
    if (m_currentTrackFormatLabel != nextTrackFormatLabel) {
        m_currentTrackFormatLabel = nextTrackFormatLabel;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackChannels != nextTrackChannels) {
        m_currentTrackChannels = nextTrackChannels;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (snapshot.playback.present && m_automaticMoggLayout != snapshot.playback.automaticMoggLayout) {
        m_automaticMoggLayout = snapshot.playback.automaticMoggLayout;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackChannelLabels != nextChannelLabels) {
        m_currentTrackChannelLabels = nextChannelLabels;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackTreeKeys != nextTrackTreeKeys) {
        m_currentTrackTreeKeys = nextTrackTreeKeys;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackLibraryPath != nextTrackLibraryPath) {
        m_currentTrackLibraryPath = nextTrackLibraryPath;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackSampleRateHz != nextTrackSampleRateHz) {
        m_currentTrackSampleRateHz = nextTrackSampleRateHz;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackBitDepth != nextTrackBitDepth) {
        m_currentTrackBitDepth = nextTrackBitDepth;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackCurrentBitrateKbps != nextTrackCurrentBitrateKbps) {
        m_currentTrackCurrentBitrateKbps = nextTrackCurrentBitrateKbps;
        changed = true;
        trackMetadataSignalChanged = true;
    }

    // The backend's cover choice: the track's metadata, or its queue row
    // until the metadata arrives. Without either, the track's cover is not
    // known yet, which is not the same as no cover: the cover shown stays
    // until the track's metadata tells it, so a placeholder shows only for
    // a track known to have none. The metadata until then is the track
    // before's, which the backend keeps until it has read the new one's.
    QString currentCover;
    // The track whose cover it is: the current track's, or the track
    // before's while it stays.
    QString currentCoverTrackPath;
    // Whether the cover has a cover's name, which only the metadata's cover
    // tells; unknown for the queue row's.
    QVariant currentCoverNamed;
    if (!currentPath.isEmpty()) {
        currentCover = metadataCoverUrl.isEmpty() ? queueTrackCover : metadataCoverUrl;
        currentCoverTrackPath = currentPath;
        if (!metadataCoverUrl.isEmpty()) {
            currentCoverNamed = snapshot.metadata.coverNamed;
        }
        if (currentCover.isEmpty() && !metadataMatchesCurrentPath) {
            currentCover = m_currentTrackCoverPath;
            currentCoverTrackPath = m_currentTrackCoverTrackPath;
            currentCoverNamed = m_currentTrackCoverNamed;
        }
    }
    if (m_currentTrackCoverPath != currentCover) {
        m_currentTrackCoverPath = currentCover;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    if (m_currentTrackCoverNamed != currentCoverNamed) {
        m_currentTrackCoverNamed = currentCoverNamed;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    // The same image becoming the current track's own is a change too.
    if (m_currentTrackCoverTrackPath != currentCoverTrackPath) {
        m_currentTrackCoverTrackPath = currentCoverTrackPath;
        changed = true;
        trackMetadataSignalChanged = true;
    }
    finishSnapshotSection(snapshotTrackMs);

    const double dbRange = snapshot.settings.present
        ? static_cast<double>(snapshot.settings.dbRange)
        : m_dbRange;
    const int fftSize = snapshot.settings.present ? snapshot.settings.fftSize : m_fftSize;
    if (m_fftSize != fftSize) {
        m_fftSize = fftSize;
        changed = true;
        snapshotSignalChanged = true;
    }

    if (snapshot.settings.present) {
        const bool firstMode = !m_spectrogramViewMode.has_value();
        const int previousMode = spectrogramViewMode();
        m_spectrogramViewMode = std::clamp(snapshot.settings.spectrogramViewMode, 0, 1);
        if (previousMode != spectrogramViewMode()) {
            // Restore the lanes before the first track's metadata. Later
            // snapshots coalesce like display mode, so an older snapshot
            // cannot briefly undo a change in Preferences.
            if (firstMode) {
                notifySpectrogramViewMode();
            }
            changed = true;
            snapshotSignalChanged = true;
        }
    }

    const int spectrogramDisplayMode = std::clamp(
        snapshot.settings.present
            ? snapshot.settings.spectrogramDisplayMode
            : m_spectrogramDisplayMode,
        0,
        1);
    if (m_spectrogramDisplayMode != spectrogramDisplayMode) {
        m_spectrogramDisplayMode = spectrogramDisplayMode;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int viewerFullscreenMode = std::clamp(
        snapshot.settings.present
            ? snapshot.settings.viewerFullscreenMode
            : m_viewerFullscreenMode,
        0,
        1);
    if (m_viewerFullscreenMode != viewerFullscreenMode) {
        m_viewerFullscreenMode = viewerFullscreenMode;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool preventDisplaySleepInFullscreen = snapshot.settings.present
        ? snapshot.settings.preventDisplaySleepInFullscreen
        : m_preventDisplaySleepInFullscreen;
    if (m_preventDisplaySleepInFullscreen != preventDisplaySleepInFullscreen) {
        m_preventDisplaySleepInFullscreen = preventDisplaySleepInFullscreen;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool showFullscreenTitleStrip = snapshot.settings.present
        ? snapshot.settings.showFullscreenTitleStrip
        : m_showFullscreenTitleStrip;
    if (m_showFullscreenTitleStrip != showFullscreenTitleStrip) {
        m_showFullscreenTitleStrip = showFullscreenTitleStrip;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool stretchShortTracks = snapshot.settings.present
        ? snapshot.settings.stretchShortTracks
        : m_stretchShortTracks;
    if (m_stretchShortTracks != stretchShortTracks) {
        m_stretchShortTracks = stretchShortTracks;
        changed = true;
        snapshotSignalChanged = true;
    }

    if (!qFuzzyCompare(m_dbRange + 1.0, dbRange + 1.0)) {
        m_dbRange = dbRange;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool logScale = snapshot.settings.present ? snapshot.settings.logScale : m_logScale;
    if (m_logScale != logScale) {
        m_logScale = logScale;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool showLevelMeter = snapshot.settings.present ? snapshot.settings.showLevelMeter : m_showLevelMeter;
    if (m_showLevelMeter != showLevelMeter) {
        m_showLevelMeter = showLevelMeter;
        changed = true;
    }
    if (snapshot.settings.present && m_includeVideos != snapshot.settings.includeVideos) {
        m_includeVideos = snapshot.settings.includeVideos;
        changed = true;
        snapshotSignalChanged = true;
    }
    const bool libraryWatchEnabled =
        snapshot.settings.present ? snapshot.settings.libraryWatchEnabled : m_libraryWatchEnabled;
    if (m_libraryWatchEnabled != libraryWatchEnabled) {
        m_libraryWatchEnabled = libraryWatchEnabled;
        changed = true;
        snapshotSignalChanged = true;
    }
    if (snapshot.settings.present && snapshot.settings.hasQueueColumnWidths) {
        applyBackendQueueColumnWidths(
            snapshot.settings.queueColumnWidths, snapshot.settings.queueColumnWidthsGeneration);
    }
    if (snapshot.settings.present && snapshot.settings.hasKeyboardShortcuts) {
        applyBackendKeyboardShortcuts(
            snapshot.settings.keyboardShortcuts, snapshot.settings.keyboardShortcutsGeneration);
    }
    const bool showFps = snapshot.settings.present ? snapshot.settings.showFps : m_showFps;
    if (m_showFps != showFps) {
        m_showFps = showFps;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool showSpectrogramCrosshair = snapshot.settings.present
        ? snapshot.settings.showSpectrogramCrosshair
        : m_showSpectrogramCrosshair;
    if (m_showSpectrogramCrosshair != showSpectrogramCrosshair) {
        m_showSpectrogramCrosshair = showSpectrogramCrosshair;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool showSpectrogramScale = snapshot.settings.present
        ? snapshot.settings.showSpectrogramScale
        : m_showSpectrogramScale;
    if (m_showSpectrogramScale != showSpectrogramScale) {
        m_showSpectrogramScale = showSpectrogramScale;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool showFrequencyLegend = snapshot.settings.present
        ? snapshot.settings.showFrequencyLegend
        : m_showFrequencyLegend;
    if (m_showFrequencyLegend != showFrequencyLegend) {
        m_showFrequencyLegend = showFrequencyLegend;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int channelButtonsVisibility = std::clamp(
        snapshot.settings.present
            ? snapshot.settings.channelButtonsVisibility
            : m_channelButtonsVisibility,
        0, 2);
    if (m_channelButtonsVisibility != channelButtonsVisibility) {
        m_channelButtonsVisibility = channelButtonsVisibility;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool spectrogramZoomEnabled = snapshot.settings.present
        ? snapshot.settings.spectrogramZoomEnabled
        : m_spectrogramZoomEnabled;
    if (m_spectrogramZoomEnabled != spectrogramZoomEnabled) {
        m_spectrogramZoomEnabled = spectrogramZoomEnabled;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool spectrogramFrequencyCap = snapshot.settings.present
        ? snapshot.settings.spectrogramFrequencyCap
        : m_spectrogramFrequencyCap;
    if (m_spectrogramFrequencyCap != spectrogramFrequencyCap) {
        m_spectrogramFrequencyCap = spectrogramFrequencyCap;
        changed = true;
        snapshotSignalChanged = true;
    }

    if (snapshot.settings.present && (snapshot.settings.audioOutputId != m_audioOutputId
        || snapshot.settings.audioOutputName != m_audioOutputName
        || snapshot.settings.pauseOnOutputDisconnect != m_pauseOnOutputDisconnect
        || snapshot.settings.audioDevices != m_audioDevices)) {
        m_audioOutputId = snapshot.settings.audioOutputId;
        m_audioOutputName = snapshot.settings.audioOutputName;
        m_pauseOnOutputDisconnect = snapshot.settings.pauseOnOutputDisconnect;
        m_audioDevices = snapshot.settings.audioDevices;
        changed = true;
        snapshotSignalChanged = true;
    }

    if (snapshot.settings.present && snapshot.settings.hasReplayGain) {
        const int mode = snapshot.settings.replayGainMode;
        const double preampDb = snapshot.settings.replayGainPreampDb;
        const double untaggedDb = snapshot.settings.replayGainUntaggedDb;
        const bool showInStatusBar = snapshot.settings.showReplayGainInStatusBar;
        if (m_replayGainMode != mode || m_replayGainPreampDb != preampDb
            || m_replayGainUntaggedDb != untaggedDb
            || m_showReplayGainInStatusBar != showInStatusBar) {
            m_replayGainMode = mode;
            m_replayGainPreampDb = preampDb;
            m_replayGainUntaggedDb = untaggedDb;
            m_showReplayGainInStatusBar = showInStatusBar;
            changed = true;
            snapshotSignalChanged = true;
        }
    }

    const bool lastFmShowScrobbleProgress = snapshot.settings.present
        ? snapshot.settings.lastFmShowScrobbleProgress
        : m_lastFmShowScrobbleProgress;
    if (m_lastFmShowScrobbleProgress != lastFmShowScrobbleProgress) {
        m_lastFmShowScrobbleProgress = lastFmShowScrobbleProgress;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool lastFmNowPlayingShortTracks = snapshot.settings.present
        ? snapshot.settings.lastFmNowPlayingShortTracks
        : m_lastFmNowPlayingShortTracks;
    if (m_lastFmNowPlayingShortTracks != lastFmNowPlayingShortTracks) {
        m_lastFmNowPlayingShortTracks = lastFmNowPlayingShortTracks;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool lastFmSendScrobblesAtPlayEnd = snapshot.settings.present
        ? snapshot.settings.lastFmSendScrobblesAtPlayEnd
        : m_lastFmSendScrobblesAtPlayEnd;
    if (m_lastFmSendScrobblesAtPlayEnd != lastFmSendScrobblesAtPlayEnd) {
        m_lastFmSendScrobblesAtPlayEnd = lastFmSendScrobblesAtPlayEnd;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool systemMediaControlsEnabled = snapshot.settings.present
        ? snapshot.settings.systemMediaControlsEnabled
        : m_systemMediaControlsEnabled;
    if (m_systemMediaControlsEnabled != systemMediaControlsEnabled) {
        m_systemMediaControlsEnabled = systemMediaControlsEnabled;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int settingsSortMode = std::clamp(
        snapshot.settings.present ? snapshot.settings.librarySortMode : m_librarySortMode,
        0,
        1);
    if (m_librarySortMode != settingsSortMode) {
        m_librarySortMode = settingsSortMode;
        changed = true;
        librarySignalChanged = true;
    }
    finishSnapshotSection(snapshotSettingsMs);

    const bool lastFmEnabled = snapshot.lastfm.present ? snapshot.lastfm.enabled : m_lastFmScrobblingEnabled;
    if (m_lastFmScrobblingEnabled != lastFmEnabled) {
        m_lastFmScrobblingEnabled = lastFmEnabled;
        changed = true;
        snapshotSignalChanged = true;
    }

    const bool lastFmBuildConfigured = snapshot.lastfm.present
        ? snapshot.lastfm.buildConfigured
        : m_lastFmBuildConfigured;
    if (m_lastFmBuildConfigured != lastFmBuildConfigured) {
        m_lastFmBuildConfigured = lastFmBuildConfigured;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int lastFmAuthState = snapshot.lastfm.present ? snapshot.lastfm.authState : m_lastFmAuthState;
    if (m_lastFmAuthState != lastFmAuthState) {
        m_lastFmAuthState = lastFmAuthState;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int lastFmPendingScrobbleCount = snapshot.lastfm.present
        ? snapshot.lastfm.pendingScrobbleCount
        : m_lastFmPendingScrobbleCount;
    if (m_lastFmPendingScrobbleCount != lastFmPendingScrobbleCount) {
        m_lastFmPendingScrobbleCount = lastFmPendingScrobbleCount;
        changed = true;
        snapshotSignalChanged = true;
    }

    const QString lastFmUsername = snapshot.lastfm.present ? snapshot.lastfm.username : m_lastFmUsername;
    if (m_lastFmUsername != lastFmUsername) {
        m_lastFmUsername = lastFmUsername;
        changed = true;
        snapshotSignalChanged = true;
    }

    // Worded here, from the kind and values the backend sends.
    const QString lastFmStatusText =
        snapshot.lastfm.present ? ::lastFmStatusText(snapshot.lastfm.status) : m_lastFmStatusText;
    if (m_lastFmStatusText != lastFmStatusText) {
        m_lastFmStatusText = lastFmStatusText;
        changed = true;
        snapshotSignalChanged = true;
    }

    const int lastFmDroppedScrobbleCount = snapshot.lastfm.present
        ? static_cast<int>(qMin<quint32>(snapshot.lastfm.droppedScrobbleCount,
                                         static_cast<quint32>(std::numeric_limits<int>::max())))
        : m_lastFmDroppedScrobbleCount;
    if (m_lastFmDroppedScrobbleCount != lastFmDroppedScrobbleCount) {
        m_lastFmDroppedScrobbleCount = lastFmDroppedScrobbleCount;
        changed = true;
        snapshotSignalChanged = true;
    }

    const QString lastFmAuthUrl = snapshot.lastfm.present ? snapshot.lastfm.authUrl : m_lastFmAuthUrl;
    if (m_lastFmAuthUrl != lastFmAuthUrl) {
        m_lastFmAuthUrl = lastFmAuthUrl;
        changed = true;
        snapshotSignalChanged = true;
    }
    if (!m_lastFmAuthUrl.trimmed().isEmpty() && m_lastOpenedExternalUrl != m_lastFmAuthUrl) {
        const QUrl authUrl(m_lastFmAuthUrl);
        if (authUrl.isValid()) {
            QDesktopServices::openUrl(authUrl);
            m_lastOpenedExternalUrl = m_lastFmAuthUrl;
        }
    }
    if (m_lastFmAuthUrl.trimmed().isEmpty()) {
        m_lastOpenedExternalUrl.clear();
    }

    if (snapshot.lastfm.present) {
        const auto clampMs = [](quint32 ms) {
            return static_cast<int>(std::min<quint32>(ms, std::numeric_limits<int>::max()));
        };
        const int listenedMs = clampMs(snapshot.lastfm.scrobbleListenedMs);
        const int thresholdMs = clampMs(snapshot.lastfm.scrobbleThresholdMs);
        if (m_lastFmScrobblingPaused != snapshot.lastfm.scrobblingPaused
            || m_lastFmScrobbleState != snapshot.lastfm.scrobbleState
            || m_lastFmScrobbleIneligibility != snapshot.lastfm.scrobbleIneligibility
            || m_lastFmScrobbleListenedMs != listenedMs
            || m_lastFmScrobbleThresholdMs != thresholdMs
            || m_lastFmScrobbleMessage != snapshot.lastfm.scrobbleMessage) {
            m_lastFmScrobblingPaused = snapshot.lastfm.scrobblingPaused;
            m_lastFmScrobbleState = snapshot.lastfm.scrobbleState;
            m_lastFmScrobbleIneligibility = snapshot.lastfm.scrobbleIneligibility;
            m_lastFmScrobbleListenedMs = listenedMs;
            m_lastFmScrobbleThresholdMs = thresholdMs;
            m_lastFmScrobbleMessage = snapshot.lastfm.scrobbleMessage;
            changed = true;
            m_pollLastFmScrobbleChanged = true;
        }
    }
    finishSnapshotSection(snapshotLastFmMs);

    const bool scanInProgress = snapshot.library.present ? snapshot.library.scanInProgress : m_libraryScanInProgress;
    if (m_libraryScanInProgress != scanInProgress) {
        m_libraryScanInProgress = scanInProgress;
        changed = true;
        libraryScanSignalChanged = true;
    }

    const bool loaded = snapshot.library.present ? snapshot.library.loaded : m_libraryLoaded;
    if (m_libraryLoaded != loaded) {
        m_libraryLoaded = loaded;
        changed = true;
        librarySignalChanged = true;
    }

    const int roots = snapshot.library.present ? snapshot.library.rootCount : m_libraryRootCount;
    if (m_libraryRootCount != roots) {
        m_libraryRootCount = roots;
        changed = true;
        librarySignalChanged = true;
    }

    const int tracks = snapshot.library.present ? snapshot.library.trackCount : m_libraryTrackCount;
    if (m_libraryTrackCount != tracks) {
        m_libraryTrackCount = tracks;
        changed = true;
        librarySignalChanged = true;
    }

    const int artists = snapshot.library.present ? snapshot.library.artistCount : m_libraryArtistCount;
    if (m_libraryArtistCount != artists) {
        m_libraryArtistCount = artists;
        changed = true;
        librarySignalChanged = true;
    }

    const int albums = snapshot.library.present ? snapshot.library.albumCount : m_libraryAlbumCount;
    if (m_libraryAlbumCount != albums) {
        m_libraryAlbumCount = albums;
        changed = true;
        librarySignalChanged = true;
    }

    const QStringList rootPaths = snapshot.library.present ? snapshot.library.rootPaths : m_libraryRoots;
    if (m_libraryRoots != rootPaths) {
        m_libraryRoots = rootPaths;
        changed = true;
        librarySignalChanged = true;
    }

    QVariantList rootEntries = m_libraryRootEntries;
    if (snapshot.library.present) {
        rootEntries.clear();
        rootEntries.reserve(snapshot.library.rootEntries.size());
        for (const auto &root : snapshot.library.rootEntries) {
            const QString trimmedName = normalizeRootNameArg(root.name);
            QVariantMap entry;
            entry.insert(QStringLiteral("path"), root.path);
            entry.insert(QStringLiteral("name"), trimmedName);
            entry.insert(
                QStringLiteral("displayName"),
                trimmedName.isEmpty() ? root.path : trimmedName);
            entry.insert(QStringLiteral("searchLabel"), rootSearchLabel(root.path, trimmedName));
            entry.insert(QStringLiteral("unwatchedReason"), root.unwatchedReason);
            const QString scanProblem = translatedFileProblem(root.scanProblem);
            entry.insert(QStringLiteral("scanProblem"), scanProblem);
            entry.insert(QStringLiteral("trackCount"), root.trackCount);
            rootEntries.push_back(entry);
            // Told once per root and reason; the preferences show it while it
            // lasts. An expected one, a network or FUSE file system, is only logged.
            const QString prefix = root.path + QLatin1Char('\n');
            if (root.scanProblem == unsupportedMogg && !m_reportedRootWarnings.contains(prefix + root.scanProblem)) {
                m_reportedRootWarnings.insert(prefix + root.scanProblem);
                reportError(BinaryBridgeCodec::ErrorCategoryLibrary, scanProblem,
                            root.path, BinaryBridgeCodec::ErrorSeverityWarning);
            }
            const QString reported = prefix + root.unwatchedReason;
            if (!root.unwatchedReason.isEmpty() && !m_reportedRootWarnings.contains(reported)) {
                m_reportedRootWarnings.insert(reported);
                if (root.unwatchedExpected) {
                    logDiagnostic(QStringLiteral("library"),
                                  QStringLiteral("not watching %1: %2")
                                      .arg(root.path, root.unwatchedReason));
                } else {
                    reportError(BinaryBridgeCodec::ErrorCategoryLibrary,
                                i18nc("@info folder name, reason",
                                      "Not watched for changes in library folder %1: %2",
                                      trimmedName.isEmpty() ? root.path : trimmedName,
                                      root.unwatchedReason),
                                root.path, BinaryBridgeCodec::ErrorSeverityWarning);
                }
            }
        }
    }
    if (m_libraryRootEntries != rootEntries) {
        m_libraryRootEntries = rootEntries;
        changed = true;
        librarySignalChanged = true;
    }

    const QString libraryLastError = snapshot.library.present ? snapshot.library.lastError : m_libraryLastError;
    if (m_libraryLastError != libraryLastError) {
        m_libraryLastError = libraryLastError;
        if (!m_libraryLastError.trimmed().isEmpty()) {
            reportError(BinaryBridgeCodec::ErrorCategoryLibrary, m_libraryLastError);
        }
        librarySignalChanged = true;
    }

    if (!m_pendingAddRootPath.isEmpty()) {
        const bool fresh = m_pendingAddRootIssuedMs > 0 && (nowMs - m_pendingAddRootIssuedMs) <= 10000;
        const bool rootAppeared = rootPaths.contains(m_pendingAddRootPath);
        if (!fresh || rootAppeared || m_libraryScanInProgress) {
            m_pendingAddRootPath.clear();
            m_pendingAddRootIssuedMs = 0;
        }
    }

    const int librarySortMode = std::clamp(
        snapshot.library.present ? snapshot.library.sortMode : m_librarySortMode,
        0,
        1);
    if (m_librarySortMode != librarySortMode) {
        m_librarySortMode = librarySortMode;
        changed = true;
        librarySignalChanged = true;
    }

    const int rootsCompleted = snapshot.library.present ? std::max(0, snapshot.library.rootsCompleted) : m_libraryScanRootsCompleted;
    const int rootsTotal = snapshot.library.present ? std::max(0, snapshot.library.rootsTotal) : m_libraryScanRootsTotal;
    const int discovered = snapshot.library.present ? std::max(0, snapshot.library.filesDiscovered) : m_libraryScanDiscovered;
    const int processed = snapshot.library.present ? std::max(0, snapshot.library.filesProcessed) : m_libraryScanProcessed;
    const int total = snapshot.library.present ? std::max(-1, snapshot.library.filesTotal) : m_libraryScanTotal;
    const double filesPerSecond = snapshot.library.present ? snapshot.library.filesPerSecond : m_libraryScanFilesPerSecond;
    const double etaSeconds = snapshot.library.present ? snapshot.library.etaSeconds : m_libraryScanEtaSeconds;

    if (m_libraryScanRootsCompleted != rootsCompleted) {
        m_libraryScanRootsCompleted = rootsCompleted;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (m_libraryScanRootsTotal != rootsTotal) {
        m_libraryScanRootsTotal = rootsTotal;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (m_libraryScanDiscovered != discovered) {
        m_libraryScanDiscovered = discovered;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (m_libraryScanProcessed != processed) {
        m_libraryScanProcessed = processed;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (m_libraryScanTotal != total) {
        m_libraryScanTotal = total;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (!qFuzzyCompare(m_libraryScanFilesPerSecond + 1.0, filesPerSecond + 1.0)) {
        m_libraryScanFilesPerSecond = filesPerSecond;
        changed = true;
        libraryScanSignalChanged = true;
    }
    if (!qFuzzyCompare(m_libraryScanEtaSeconds + 2.0, etaSeconds + 2.0)) {
        m_libraryScanEtaSeconds = etaSeconds;
        changed = true;
        libraryScanSignalChanged = true;
    }

    finishSnapshotSection(snapshotLibraryMs);
    if (snapshot.queueUndo.present) {
        applyQueueUndo(snapshot.queueUndo);
    }
    if (playbackSignalChanged) {
        m_pollPlaybackChanged = true;
    }
    if (trackIdentitySignalChanged) {
        m_pollTrackIdentityChanged = true;
    }
    if (trackMetadataSignalChanged) {
        m_pollTrackMetadataChanged = true;
    }
    if (snapshotSignalChanged) {
        m_pollSnapshotChanged = true;
    }
    if (queueSignalChanged) {
        m_pollQueueChanged = true;
    }
    if (librarySignalChanged) {
        m_pollLibraryChanged = true;
    }
    if (libraryScanSignalChanged) {
        m_pollLibraryScanChanged = true;
    }
    if (profileSnapshot) {
        const double snapshotTotalMs =
            static_cast<double>(snapshotProfileTimer.nsecsElapsed()) / 1000000.0;
        const double snapshotMaxSectionMs =
            std::max({snapshotPlaybackMs,
                      snapshotQueueMs,
                      snapshotTrackMs,
                      snapshotSettingsMs,
                      snapshotLastFmMs,
                      snapshotLibraryMs});
        if ((snapshotTotalMs >= 4.0 || snapshotMaxSectionMs >= 2.0)
            && shouldEmitUiProfileLog(nowMs, &m_lastSnapshotApplyProfileLogMs, 50)) {
            FERROUS_PROFILE_LOG_DIAGNOSTIC(
                QStringLiteral("ui-prof"),
                QStringLiteral(
                    "snapshot_apply ms=%1 playback_ms=%2 queue_ms=%3 track_ms=%4 "
                    "settings_ms=%5 lastfm_ms=%6 library_ms=%7 queue_tracks=%8 "
                    "root_entries=%9 changed=%10")
                    .arg(snapshotTotalMs, 0, 'f', 2)
                    .arg(snapshotPlaybackMs, 0, 'f', 2)
                    .arg(snapshotQueueMs, 0, 'f', 2)
                    .arg(snapshotTrackMs, 0, 'f', 2)
                    .arg(snapshotSettingsMs, 0, 'f', 2)
                    .arg(snapshotLastFmMs, 0, 'f', 2)
                    .arg(snapshotLibraryMs, 0, 'f', 2)
                    .arg(m_queueLength)
                    .arg(snapshot.library.present ? snapshot.library.rootEntries.size() : m_libraryRootEntries.size())
                    .arg(changed ? 1 : 0));
        }
    }

    return changed;
}

void BridgeClient::applyQueueUndo(const BinaryBridgeCodec::DecodedQueueUndo &undo) {
    if (m_queueUndoId != undo.offerId || m_queueUndoKind != undo.kind
        || m_queueRedoId != undo.redoId || m_queueRedoKind != undo.redoKind) {
        m_queueUndoId = undo.offerId;
        m_queueUndoKind = undo.kind;
        m_queueRedoId = undo.redoId;
        m_queueRedoKind = undo.redoKind;
        emit queueUndoChanged();
    }
    // Each undo's or redo's rows are selected once, and only while the rows are the
    // ones it left; later edits withdraw them in the backend.
    if (undo.restoredId == 0 || undo.restoredId == m_queueUndoRestoredId
        || m_queueRevision == 0 || undo.restoredRevision > m_queueRevision) {
        return;
    }
    m_queueUndoRestoredId = undo.restoredId;
    QVariantList rows;
    for (const auto &[start, count] : undo.restoredRanges) {
        const qint64 end = std::min<qint64>(qint64{start} + count, m_queueLength);
        for (qint64 row = start; row < end; ++row) {
            rows.push_back(static_cast<int>(row));
        }
    }
    if (!rows.isEmpty()) {
        emit queueUndoRestored(rows);
    }
}

QString BridgeClient::formatLength(double seconds) {
    return PlaybackClock::formatLength(seconds);
}

QString BridgeClient::formatDurationCompact(double seconds) {
    return formatQueueDuration(seconds);
}
