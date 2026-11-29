// SPDX-License-Identifier: GPL-3.0-or-later

#include "PropertiesController.h"

#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>


#include "BridgeClient.h"
#include "FerrousBridgeFfi.h"
#include "QueueRows.h"

namespace {

bool requestCancelled(const void *context) {
    return static_cast<const std::atomic_bool *>(context)->load();
}

// A worker's answer, parsed off the UI thread.
struct ParsedResponse {
    bool answered{false};
    QVariantMap details;
};

} // namespace

PropertiesController::PropertiesController(BridgeClient *bridge, QObject *parent)
    : QObject(parent)
    , m_workerPool(new QThreadPool()) {
    if (bridge != nullptr) {
        watchQueue(qobject_cast<const QueueRowsModel *>(bridge->queueRows()));
    }
}

PropertiesController::~PropertiesController() {
    stopRunning();
    if (m_workerPool->waitForDone(kExitWaitMs)) {
        delete m_workerPool;
    }
    // Otherwise deleting the pool would wait for the stalled read, which
    // only reads, so it is left to end with the process.
}

bool PropertiesController::loading() const {
    return m_loading;
}

QString PropertiesController::kind() const {
    return m_kind;
}

QString PropertiesController::subject() const {
    return m_subject;
}

QString PropertiesController::title() const {
    return m_title;
}

int PropertiesController::itemCount() const {
    return m_itemCount;
}

QVariantMap PropertiesController::details() const {
    return m_details;
}

QString PropertiesController::errorText() const {
    return m_errorText;
}

QVariantList PropertiesController::queueRows() const {
    return m_queueRows;
}

QByteArray PropertiesController::execute(const QByteArray &payload, const CancelFlag &cancelled) {
    std::size_t len = 0;
    std::uint8_t *raw = ferrous_ffi_properties_load(reinterpret_cast<const std::uint8_t *>(payload.constData()),
                                                    static_cast<std::size_t>(payload.size()), &len,
                                                    requestCancelled, cancelled.get());
    QByteArray response;
    if (raw != nullptr) {
        response = QByteArray(reinterpret_cast<const char *>(raw), static_cast<qsizetype>(len));
        ferrous_ffi_tag_editor_free_buffer(raw, len);
    }
    return response;
}

void PropertiesController::stopRunning() {
    ++m_generation;
    if (m_cancelled) {
        m_cancelled->store(true);
        m_cancelled.reset();
    }
}

bool PropertiesController::load(const QVariantMap &request) {
    const QVariantList items = request.value(QStringLiteral("items")).toList();
    if (items.isEmpty()) {
        return false;
    }
    stopRunning();
    const quint64 generation = m_generation;
    m_cancelled = std::make_shared<std::atomic_bool>(false);
    m_loading = true;
    m_kind.clear();
    m_subject = request.value(QStringLiteral("subject")).toString();
    m_title = request.value(QStringLiteral("title")).toString();
    m_itemCount = static_cast<int>(items.size());
    m_details.clear();
    m_errorText.clear();
    emit changed();
    refreshQueueRows();

    QJsonObject payload;
    payload.insert(QStringLiteral("items"), QJsonValue::fromVariant(items));
    const QByteArray bytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    auto *watcher = new QFutureWatcher<ParsedResponse>(this);
    connect(watcher, &QFutureWatcher<ParsedResponse>::finished, this, [this, watcher, generation]() {
        watcher->deleteLater();
        if (generation != m_generation) {
            return;
        }
        const ParsedResponse response = watcher->result();
        m_cancelled.reset();
        m_loading = false;
        m_details = response.details;
        m_kind = m_details.value(QStringLiteral("kind")).toString();
        if (!response.answered) {
            // The dialog says that it could not be read; there is no more
            // to tell.
            m_kind = QStringLiteral("error");
        } else if (m_details.contains(QStringLiteral("error"))) {
            m_kind = QStringLiteral("error");
            m_errorText = m_details.value(QStringLiteral("error")).toString();
        }
        emit changed();
        refreshQueueRows();
    });
    // The worker owns its input, its flag and the function it runs; it never
    // touches the controller.
    watcher->setFuture(QtConcurrent::run(m_workerPool, [execute = m_execute, bytes, cancelled = m_cancelled]() {
        ParsedResponse parsed;
        const QByteArray response = execute(bytes, cancelled);
        const QJsonDocument document = QJsonDocument::fromJson(response);
        if (document.isObject()) {
            parsed.answered = true;
            parsed.details = document.object().toVariantMap();
        }
        return parsed;
    }));
    return true;
}

void PropertiesController::close() {
    stopRunning();
    const bool hadQueueRows = !m_queueRows.isEmpty();
    m_loading = false;
    m_kind.clear();
    m_subject.clear();
    m_title.clear();
    m_itemCount = 0;
    m_details.clear();
    m_errorText.clear();
    m_queueRows.clear();
    emit changed();
    if (hadQueueRows) {
        emit queueRowsChanged();
    }
}

void PropertiesController::watchQueue(const QueueRowsModel *rows) {
    m_queue = rows;
    if (rows == nullptr) {
        return;
    }
    // Every edit that can put the track on other rows. A move keeps the
    // queue's length, and so its count and totals, which queueChanged
    // follows.
    connect(rows, &QAbstractItemModel::rowsInserted, this, &PropertiesController::scheduleQueueRowsRefresh);
    connect(rows, &QAbstractItemModel::rowsRemoved, this, &PropertiesController::scheduleQueueRowsRefresh);
    connect(rows, &QAbstractItemModel::rowsMoved, this, &PropertiesController::scheduleQueueRowsRefresh);
    connect(rows, &QAbstractItemModel::modelReset, this, &PropertiesController::scheduleQueueRowsRefresh);
    // A row given another file, as by a rename, changes with no roles named;
    // the play-next marks name theirs.
    connect(rows, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                if (roles.isEmpty()) {
                    scheduleQueueRowsRefresh();
                }
            });
}

void PropertiesController::scheduleQueueRowsRefresh() {
    // The bridge applies a queue update's edits in one turn of the event
    // loop, each with its row signals: the rows are read once, after them
    // all, and only while a track's details show.
    if (m_queueRefreshPending || m_kind != QStringLiteral("track")) {
        return;
    }
    m_queueRefreshPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            m_queueRefreshPending = false;
            refreshQueueRows();
        },
        Qt::QueuedConnection);
}

void PropertiesController::refreshQueueRows() {
    QVariantList rows;
    const QString path = m_kind == QStringLiteral("track") ? m_details.value(QStringLiteral("path")).toString()
                                                            : QString{};
    // The index of the rows' paths answers at once for a track the queue
    // does not hold.
    if (!path.isEmpty() && m_queue != nullptr && m_queue->containsPath(path)) {
        const int count = m_queue->rowCount();
        for (int index = 0; index < count; ++index) {
            const QueueRowData *row = m_queue->rowAt(index);
            if (row != nullptr && row->path == path) {
                rows.push_back(index + 1);
            }
        }
    }
    if (rows != m_queueRows) {
        m_queueRows = rows;
        emit queueRowsChanged();
    }
}
