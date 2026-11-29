// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

class BridgeClient;
class QThreadPool;
class QueueRowsModel;

// What the Properties dialog shows: the details of a track, or a summary of
// a set of library items, read by the backend on a worker of its own (see
// ferrous_ffi_properties_load), never on the UI or bridge thread. A newer
// request, or close(), stops the one before, whose answer is dropped.
class PropertiesController final : public QObject {
    Q_OBJECT
    // Whether a request is being read.
    Q_PROPERTY(bool loading READ loading NOTIFY changed)
    // What the details are of: "track", "set" for any other request, or
    // "error" when the library could not be read; empty while loading.
    Q_PROPERTY(QString kind READ kind NOTIFY changed)
    // What the request was about, as its menu named it: "track", "album",
    // "section", "artist", "root", "library" or "selection".
    Q_PROPERTY(QString subject READ subject NOTIFY changed)
    // The name of what the request was about, as the row showed it.
    Q_PROPERTY(QString title READ title NOTIFY changed)
    // How many items the request named, as a selection counts them.
    Q_PROPERTY(int itemCount READ itemCount NOTIFY changed)
    // The backend's answer, as its JSON has it.
    Q_PROPERTY(QVariantMap details READ details NOTIFY changed)
    Q_PROPERTY(QString errorText READ errorText NOTIFY changed)
    // For a track's details: the queue's rows that hold the track, counted
    // from 1, as the queue numbers them. They follow the queue's rows as
    // they are inserted, removed, moved or replaced while the details show.
    Q_PROPERTY(QVariantList queueRows READ queueRows NOTIFY queueRowsChanged)

public:
    explicit PropertiesController(BridgeClient *bridge, QObject *parent = nullptr);
    ~PropertiesController() override;

    bool loading() const;
    QString kind() const;
    QString subject() const;
    QString title() const;
    int itemCount() const;
    QVariantMap details() const;
    QString errorText() const;
    QVariantList queueRows() const;

    // Reads what `request` asks about: a map of its `subject`, its
    // `title`, and its `items`, each a map of the backend's request item
    // (`kind` "track" with a `path`, "row" with a library tree `key`, or
    // "library"). Returns false, reading nothing, for a request without
    // items.
    Q_INVOKABLE bool load(const QVariantMap &request);
    // Stops the request being read and forgets the details, as the dialog
    // closes.
    Q_INVOKABLE void close();

signals:
    void changed();
    void queueRowsChanged();

private:
    using CancelFlag = std::shared_ptr<std::atomic_bool>;
    // Runs a request on a worker: the backend's answer, or nothing once
    // it was stopped. Tests answer requests with one of their own.
    using Execute = std::function<QByteArray(const QByteArray &payload, const CancelFlag &cancelled)>;
    static QByteArray execute(const QByteArray &payload, const CancelFlag &cancelled);
    // Follows `rows`, the queue's rows: the bridge's, or a test's.
    void watchQueue(const QueueRowsModel *rows);
    // Reads the queue's rows again once the edits of this turn of the
    // event loop are done.
    void scheduleQueueRowsRefresh();
    void refreshQueueRows();
    void stopRunning();

    Execute m_execute{execute};
    const QueueRowsModel *m_queue{nullptr};
    bool m_queueRefreshPending{false};
    quint64 m_generation{0};
    CancelFlag m_cancelled;
    // How long destruction waits for a running read; a read stalled on
    // unresponsive storage is left to end with the process.
    static constexpr int kExitWaitMs = 1000;
    QThreadPool *m_workerPool{nullptr};

    bool m_loading{false};
    QString m_kind;
    QString m_subject;
    QString m_title;
    int m_itemCount{0};
    QVariantMap m_details;
    QString m_errorText;
    QVariantList m_queueRows;
};
