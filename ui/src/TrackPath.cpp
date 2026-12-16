// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackPath.h"
#include "CoverImageProvider.h"

#include <algorithm>

QString TrackPath::normalizeLocalPathArg(const QString &path, quint64 *coverStamp) {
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
