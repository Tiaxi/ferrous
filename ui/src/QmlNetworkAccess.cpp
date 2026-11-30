// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlNetworkAccess.h"

#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <utility>

namespace {

// The longest URL a refusal's log line quotes whole.
constexpr qsizetype kLoggedUrlLength = 200;

// A request the engine may not make: it fails as a reply that the server
// refused would, after the caller has connected to it, and reads nothing.
class RefusedReply final : public QNetworkReply {
public:
    RefusedReply(QNetworkAccessManager::Operation operation, const QNetworkRequest &request, QObject *parent)
        : QNetworkReply(parent) {
        setRequest(request);
        setUrl(request.url());
        setOperation(operation);
        setOpenMode(QIODevice::ReadOnly);
        // For the engine's own warning, which goes to the diagnostics log;
        // the windows show no reply's error.
        setError(ContentAccessDenied, QStringLiteral("Ferrous's windows load nothing from the network"));
        QMetaObject::invokeMethod(
            this,
            [this]() {
                setFinished(true);
                emit errorOccurred(ContentAccessDenied);
                emit finished();
            },
            Qt::QueuedConnection);
    }

    void abort() override {}
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *, qint64) override { return -1; }
};

class LocalOnlyNetworkAccessManager final : public QNetworkAccessManager {
public:
    LocalOnlyNetworkAccessManager(LocalOnlyNetworkAccessFactory::RefusalLog log, QObject *parent)
        : QNetworkAccessManager(parent), m_log(std::move(log)) {}

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *outgoingData) override {
        // Reading only: a local URL takes no upload either, as a PUT to a
        // file: URL would write the file.
        const bool reads = operation == GetOperation || operation == HeadOperation;
        if (reads && LocalOnlyNetworkAccessFactory::readsLocally(request.url())) {
            return QNetworkAccessManager::createRequest(operation, request, outgoingData);
        }
        if (m_log) {
            m_log(LocalOnlyNetworkAccessFactory::refusalMessage(request.url()));
        }
        return new RefusedReply(operation, request, this);
    }

private:
    const LocalOnlyNetworkAccessFactory::RefusalLog m_log;
};

} // namespace

LocalOnlyNetworkAccessFactory::LocalOnlyNetworkAccessFactory(RefusalLog log)
    : m_log(std::move(log)) {}

QNetworkAccessManager *LocalOnlyNetworkAccessFactory::create(QObject *parent) {
    return new LocalOnlyNetworkAccessManager(m_log, parent);
}

bool LocalOnlyNetworkAccessFactory::readsLocally(const QUrl &url) {
    const QString scheme = url.scheme();
    return url.isLocalFile() || scheme == QLatin1String("qrc") || scheme == QLatin1String("data");
}

QString LocalOnlyNetworkAccessFactory::refusalMessage(const QUrl &url) {
    QString shown = url.toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment);
    if (shown.size() > kLoggedUrlLength) {
        shown = shown.left(kLoggedUrlLength) + QStringLiteral("…");
    }
    return QStringLiteral("refused to load %1: the windows load nothing from the network").arg(shown);
}
