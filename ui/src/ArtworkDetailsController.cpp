// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArtworkDetailsController.h"
#include "TrackPath.h"

#include <KLocalizedString>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QLocale>
#include <QMimeDatabase>
#include <QPointer>
#include <QStandardPaths>

#include <thread>

namespace {

std::pair<QString, quint64> imageFileKey(const QString &source) {
    quint64 stamp = 0;
    const QString path = TrackPath::normalizeLocalPathArg(source, &stamp);
    return {path, stamp};
}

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

} // namespace

QVariantMap ArtworkDetailsController::read(const QString &path) {
    QVariantMap out;

    const QString localPath = TrackPath::normalizeLocalPathArg(path);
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

void ArtworkDetailsController::request(const QString &path) {
    const auto key = imageFileKey(path);
    if (key.first.isEmpty() || m_cache.contains(key)) {
        return;
    }

    const quint64 generation = ++m_generation;
    storeDetails(key, {generation, std::nullopt});
    // A stalled mount must not delay quit. Qt waits for its global
    // thread pool at exit, so keep these reads off it.
    const QPointer<ArtworkDetailsController> self(this);
    std::thread([self, key, generation] {
        QVariantMap details = read(key.first);
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, key, generation, details = std::move(details)]() mutable {
                if (self) {
                    self->applyResult(key, generation, std::move(details));
                }
            }, Qt::QueuedConnection);
        }
    }).detach();
}

void ArtworkDetailsController::remember(const QString &path, const QVariantMap &details) {
    storeDetails({path, 0}, {++m_generation, details});
}

QVariantMap ArtworkDetailsController::cached(const QString &path) const {
    const auto it = m_cache.constFind(imageFileKey(path));
    return it != m_cache.cend() && it->details ? *it->details : QVariantMap{};
}

void ArtworkDetailsController::applyResult(
    const Key &key, quint64 generation, QVariantMap details) {
    const auto it = m_cache.constFind(key);
    if (it == m_cache.cend() || it->generation != generation) {
        return;
    }
    const QString resolvedPath = details.value(QStringLiteral("path")).toString().trimmed();
    storeDetails(key, {generation, std::move(details)});
    emit detailsChanged(key.first);
    if (!resolvedPath.isEmpty() && resolvedPath != key.first) {
        emit detailsChanged(resolvedPath);
    }
}

void ArtworkDetailsController::storeDetails(const Key &key, const Entry &entry) {
    // The viewer and the search dialog can show different revisions of
    // one file. Only the newest request may update the unversioned paths.
    const auto store = [this, &entry](const Key &alias) {
        const auto it = m_cache.constFind(alias);
        if (it == m_cache.cend() || it->generation <= entry.generation) {
            m_cache.insert(alias, entry);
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
    if (m_cache.size() > 4096) {
        m_cache.removeIf([&entry](const auto &it) {
            return it.value().details && it.value().generation < entry.generation;
        });
    }
}
