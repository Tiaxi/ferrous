// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QUrl>

namespace TrackPath {

// Accept a native path, file URL or cover provider URL from QML.
QString normalizeLocalPathArg(const QString &path, quint64 *coverStamp = nullptr);

// Decode a bridge key only for display. Keep the key for all file operations.
inline QString displayPath(const QString &key) {
    return key.startsWith(QLatin1String("file://"))
        ? QString::fromUtf8(QByteArray::fromPercentEncoding(key.mid(7).toUtf8())) : key;
}

// The bridge keeps non-UTF-8 paths as file URLs (src/path_key.rs).
// QUrl::toLocalFile would replace invalid bytes with U+FFFD.
inline QString fromBytes(const QByteArray &bytes) {
    return bytes.isValidUtf8() ? QString::fromUtf8(bytes)
        : QStringLiteral("file://") + QString::fromLatin1(bytes.toPercentEncoding("/"));
}

inline QString fromLocalUrl(const QUrl &url) {
    if (!url.host().isEmpty()) {
        return url.toLocalFile();
    }
    return fromBytes(QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1()));
}

inline QString fileUrl(const QString &key) {
    return key.startsWith(QStringLiteral("file://")) ? key : QUrl::fromLocalFile(key).toString(QUrl::FullyEncoded);
}

} // namespace TrackPath
