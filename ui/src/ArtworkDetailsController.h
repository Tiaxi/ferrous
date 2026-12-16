// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QVariantMap>

#include <optional>
#include <utility>

// Artwork metadata shared by the viewer and the iTunes dialog.
class ArtworkDetailsController : public QObject {
    Q_OBJECT

public:
    void request(const QString &path);
    QVariantMap cached(const QString &path) const;

    // The download worker reads the prepared image once. Publish its
    // details on the controller's thread when the download is accepted.
    static QVariantMap read(const QString &path);
    void remember(const QString &path, const QVariantMap &details);

signals:
    void detailsChanged(const QString &path);

private:
    using Key = std::pair<QString, quint64>; // Native path and cover stamp.
    struct Entry {
        quint64 generation;
        std::optional<QVariantMap> details; // Absent while the read is pending.
    };
    void applyResult(const Key &key, quint64 generation, QVariantMap details);
    void storeDetails(const Key &key, const Entry &entry);

    QHash<Key, Entry> m_cache;
    quint64 m_generation{0};
};
