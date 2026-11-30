// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QQmlNetworkAccessManagerFactory>
#include <QString>
#include <QUrl>

#include <functional>

// The QML engine's network access: the engine reads only what is on this
// machine, files, Qt resources and data: URLs, and refuses any other URL
// before a connection is made. Every load of the engine goes through it:
// images, in an Image or in rich text, a style control's own label
// among them, components, fonts and XMLHttpRequest. What the app fetches
// itself, the iTunes search and its images, goes through BridgeClient's own
// manager instead, and comes to QML as a local or image-provider URL.
class LocalOnlyNetworkAccessFactory final : public QQmlNetworkAccessManagerFactory {
public:
    // Takes a line for the diagnostics log for each refused request. The
    // engine refuses on the thread of its manager, an image reader's own for
    // an image, so it must be thread-safe.
    using RefusalLog = std::function<void(const QString &message)>;

    explicit LocalOnlyNetworkAccessFactory(RefusalLog log = {});

    // Called by the engine on any of its threads.
    QNetworkAccessManager *create(QObject *parent) override;

    // Whether the engine may read `url`: a file, a Qt resource or a data:
    // URL.
    static bool readsLocally(const QUrl &url);

    // What the log says of a refused request for `url`: the URL without its
    // user, query and fragment, shortened.
    static QString refusalMessage(const QUrl &url);

private:
    const RefusalLog m_log;
};
