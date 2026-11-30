// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QRecursiveMutex>
#include <QQuickAsyncImageProvider>
#include <QQuickImageResponse>
#include <QSize>
#include <QString>
#include <QThreadPool>

#include <functional>
#include <map>
#include <memory>

// The small previews of one iTunes search's suggestions, for the QML engine,
// which loads nothing from the network (LocalOnlyNetworkAccessFactory):
// BridgeClient fetches each preview when the engine first asks for it, and
// the store holds its encoded bytes until the next search or until the
// suggestions are cleared. Thread-safe: BridgeClient uses it on the GUI
// thread, the engine's image provider on the engine's threads.
class ItunesPreviewStore {
public:
    // Takes the encoded image, or nothing when there is none.
    using Waiter = std::function<void(const QByteArray &bytes)>;
    // Asks for suggestion `index`'s preview of search `generation`. Called
    // under the store's lock, on any thread, so it must only post, as
    // QMetaObject::invokeMethod does with a queued connection.
    using Fetch = std::function<void(quint64 generation, int index)>;

    void setFetch(Fetch fetch);

    // Drops the previews and the waiters for them, which get nothing, and
    // takes only `generation`'s from now on.
    void reset(quint64 generation);
    // Suggestion `index`'s preview of search `generation`, or nothing when
    // it could not be fetched: the waiters for it get it, and later ones
    // the bytes. Nothing for a search that is not the store's.
    void deliver(quint64 generation, int index, const QByteArray &bytes);
    // Gives `waiter` the preview: now, on this thread, when the store has
    // it or the search is not the store's (then nothing); otherwise when it
    // comes, on the thread that delivers it, after asking Fetch for it. A
    // ticket for cancel, or 0 when the waiter has had its answer.
    quint64 request(quint64 generation, int index, Waiter waiter);
    // Whether the ticket's waiter was waiting: then it is dropped and never
    // called.
    bool cancel(quint64 ticket);

    // The previews held, and suggestion `index`'s; for tests.
    qsizetype heldCount() const;
    QByteArray held(int index) const;

    // The image provider's name and its URL for suggestion `index`'s
    // preview of search `generation`.
    static QString providerName();
    static QString urlFor(quint64 generation, int index);
    // The search and suggestion of a provider image id; false when it is
    // none of the store's.
    static bool parseId(const QString &id, quint64 *generation, int *index);

private:
    struct Waiting {
        int index{-1};
        Waiter waiter;
    };

    mutable QMutex m_mutex;
    Fetch m_fetch;
    quint64 m_generation{0};
    QHash<int, QByteArray> m_previews;
    std::map<quint64, Waiting> m_waiting;
    quint64 m_nextTicket{0};
};

// A preview from the store, decoded on the provider's threads at the size
// the engine asks for.
class ItunesPreviewResponse final : public QQuickImageResponse {
    Q_OBJECT
public:
    ItunesPreviewResponse(std::shared_ptr<ItunesPreviewStore> store, std::shared_ptr<QThreadPool> pool,
                          const QString &id, const QSize &requestedSize);
    ~ItunesPreviewResponse() override;

    QQuickTextureFactory *textureFactory() const override;
    QString errorString() const override;
    void cancel() override;

    // The decoded preview, at most `requestedSize` when it is valid; a null
    // image and why in `errorString` for bytes that are no JPEG or PNG
    // image.
    static QImage decode(const QByteArray &bytes, const QSize &requestedSize, QString *errorString);

private:
    // What the store's waiter and the decoding job share with the response,
    // which the engine may delete before either has run.
    struct Shared {
        // Recursive: the engine may take finished, emitted under it, on the
        // thread that emits it.
        QRecursiveMutex mutex;
        ItunesPreviewResponse *response{nullptr};
        bool cancelled{false};
        // Sets the result and emits finished, once, unless the response has
        // gone.
        void finish(const QImage &image, const QString &error);
    };

    std::shared_ptr<ItunesPreviewStore> m_store;
    std::shared_ptr<Shared> m_shared;
    quint64 m_ticket{0};
    QImage m_image;
    QString m_errorString;
};

class ItunesPreviewImageProvider final : public QQuickAsyncImageProvider {
public:
    explicit ItunesPreviewImageProvider(std::shared_ptr<ItunesPreviewStore> store, int maxThreads = 2);

    QQuickImageResponse *requestImageResponse(const QString &id, const QSize &requestedSize) override;

private:
    std::shared_ptr<ItunesPreviewStore> m_store;
    // Shared with the decoding jobs, which a delivery after the engine has
    // gone may still start.
    std::shared_ptr<QThreadPool> m_pool;
};
