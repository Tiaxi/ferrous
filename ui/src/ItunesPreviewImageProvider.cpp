// SPDX-License-Identifier: GPL-3.0-or-later

#include "ItunesPreviewImageProvider.h"

#include "CoverImageProvider.h"

#include <QBuffer>
#include <QImageReader>
#include <QMutexLocker>
#include <QQuickTextureFactory>

#include <utility>
#include <vector>

// --- ItunesPreviewStore ---

void ItunesPreviewStore::setFetch(Fetch fetch) {
    QMutexLocker locker(&m_mutex);
    m_fetch = std::move(fetch);
}

void ItunesPreviewStore::reset(quint64 generation) {
    std::vector<Waiter> waiters;
    {
        QMutexLocker locker(&m_mutex);
        m_generation = generation;
        m_previews.clear();
        waiters.reserve(m_waiting.size());
        for (auto &entry : m_waiting) {
            waiters.push_back(std::move(entry.second.waiter));
        }
        m_waiting.clear();
    }
    for (const Waiter &waiter : waiters) {
        waiter({});
    }
}

void ItunesPreviewStore::deliver(quint64 generation, int index, const QByteArray &bytes) {
    std::vector<Waiter> waiters;
    {
        QMutexLocker locker(&m_mutex);
        if (generation != m_generation) {
            return;
        }
        if (!bytes.isEmpty()) {
            m_previews.insert(index, bytes);
        }
        for (auto it = m_waiting.begin(); it != m_waiting.end();) {
            if (it->second.index == index) {
                waiters.push_back(std::move(it->second.waiter));
                it = m_waiting.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const Waiter &waiter : waiters) {
        waiter(bytes);
    }
}

quint64 ItunesPreviewStore::request(quint64 generation, int index, Waiter waiter) {
    QByteArray bytes;
    {
        QMutexLocker locker(&m_mutex);
        if (generation == m_generation && index >= 0) {
            const auto held = m_previews.constFind(index);
            if (held == m_previews.constEnd()) {
                const quint64 ticket = ++m_nextTicket;
                m_waiting.emplace(ticket, Waiting{index, std::move(waiter)});
                if (m_fetch) {
                    m_fetch(generation, index);
                }
                return ticket;
            }
            bytes = held.value();
        }
    }
    waiter(bytes);
    return 0;
}

bool ItunesPreviewStore::cancel(quint64 ticket) {
    if (ticket == 0) {
        return false;
    }
    Waiter dropped;
    {
        QMutexLocker locker(&m_mutex);
        const auto it = m_waiting.find(ticket);
        if (it == m_waiting.end()) {
            return false;
        }
        // Destroyed after the lock: it holds what its response shares.
        dropped = std::move(it->second.waiter);
        m_waiting.erase(it);
    }
    return true;
}

qsizetype ItunesPreviewStore::heldCount() const {
    QMutexLocker locker(&m_mutex);
    return m_previews.size();
}

QByteArray ItunesPreviewStore::held(int index) const {
    QMutexLocker locker(&m_mutex);
    return m_previews.value(index);
}

QString ItunesPreviewStore::providerName() {
    return QStringLiteral("itunes-previews");
}

QString ItunesPreviewStore::urlFor(quint64 generation, int index) {
    return QStringLiteral("image://%1/%2/%3").arg(providerName()).arg(generation).arg(index);
}

bool ItunesPreviewStore::parseId(const QString &id, quint64 *generation, int *index) {
    const qsizetype slash = id.indexOf(QLatin1Char('/'));
    if (slash <= 0) {
        return false;
    }
    bool generationOk = false;
    bool indexOk = false;
    const quint64 parsedGeneration = QStringView(id).left(slash).toULongLong(&generationOk);
    const int parsedIndex = QStringView(id).mid(slash + 1).toInt(&indexOk);
    if (!generationOk || !indexOk || parsedIndex < 0) {
        return false;
    }
    *generation = parsedGeneration;
    *index = parsedIndex;
    return true;
}

// --- ItunesPreviewResponse ---

void ItunesPreviewResponse::Shared::finish(const QImage &image, const QString &error) {
    QMutexLocker locker(&mutex);
    if (response == nullptr) {
        return;
    }
    ItunesPreviewResponse *finished = std::exchange(response, nullptr);
    finished->m_image = image;
    finished->m_errorString = error;
    // Under the lock, so that the response is not deleted meanwhile: the
    // engine takes the signal on its image reader's thread.
    emit finished->finished();
}

ItunesPreviewResponse::ItunesPreviewResponse(std::shared_ptr<ItunesPreviewStore> store,
                                             std::shared_ptr<QThreadPool> pool, const QString &id,
                                             const QSize &requestedSize)
    : m_store(std::move(store)), m_shared(std::make_shared<Shared>()) {
    m_shared->response = this;
    quint64 generation = 0;
    int index = -1;
    if (!ItunesPreviewStore::parseId(id, &generation, &index)) {
        // Not on this thread: the engine connects to the response after it
        // has it.
        pool->start([shared = m_shared]() { shared->finish({}, QStringLiteral("No such iTunes preview")); });
        return;
    }
    m_ticket = m_store->request(
        generation, index, [shared = m_shared, pool, requestedSize](const QByteArray &bytes) {
            pool->start([shared, bytes, requestedSize]() {
                {
                    QMutexLocker locker(&shared->mutex);
                    if (shared->cancelled || shared->response == nullptr) {
                        locker.unlock();
                        shared->finish({}, {});
                        return;
                    }
                }
                if (bytes.isEmpty()) {
                    shared->finish({}, QStringLiteral("The iTunes preview couldn't be loaded"));
                    return;
                }
                QString error;
                const QImage image = decode(bytes, requestedSize, &error);
                shared->finish(image, error);
            });
        });
}

ItunesPreviewResponse::~ItunesPreviewResponse() {
    {
        QMutexLocker locker(&m_shared->mutex);
        m_shared->response = nullptr;
    }
    m_store->cancel(m_ticket);
}

QQuickTextureFactory *ItunesPreviewResponse::textureFactory() const {
    if (m_image.isNull()) {
        return nullptr;
    }
    return QQuickTextureFactory::textureFactoryForImage(m_image);
}

QString ItunesPreviewResponse::errorString() const {
    return m_errorString;
}

void ItunesPreviewResponse::cancel() {
    {
        QMutexLocker locker(&m_shared->mutex);
        m_shared->cancelled = true;
    }
    // A waiter that never ran finishes nothing: the response does. One that
    // has run has started the job that finishes it.
    if (m_store->cancel(m_ticket)) {
        m_shared->finish({}, {});
    }
}

QImage ItunesPreviewResponse::decode(const QByteArray &bytes, const QSize &requestedSize, QString *errorString) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QByteArray format = reader.format().toLower();
    if (format != "jpeg" && format != "png") {
        *errorString = QStringLiteral("The iTunes preview is no JPEG or PNG image");
        return {};
    }
    if (requestedSize.isValid()) {
        reader.setScaledSize(CoverImageResponse::decodeSize(reader.size(), requestedSize));
    }
    QImage image = reader.read();
    if (image.isNull()) {
        *errorString = reader.errorString();
    }
    return image;
}

// --- ItunesPreviewImageProvider ---

ItunesPreviewImageProvider::ItunesPreviewImageProvider(std::shared_ptr<ItunesPreviewStore> store, int maxThreads)
    : m_store(std::move(store)), m_pool(std::make_shared<QThreadPool>()) {
    m_pool->setMaxThreadCount(maxThreads);
}

QQuickImageResponse *ItunesPreviewImageProvider::requestImageResponse(const QString &id,
                                                                      const QSize &requestedSize) {
    return new ItunesPreviewResponse(m_store, m_pool, id, requestedSize);
}
