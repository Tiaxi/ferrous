// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>

#include "../src/GlobalSearchResultsModel.h"

// Keep any service the test supplied, e.g. a real tag editor or a recorder.
inline bool installTestServices(QQmlEngine &engine) {
    auto *context = engine.rootContext();
    const auto install = [&](const QString &name, const QString &file) {
        if (context->contextProperty(name).isValid()) {
            return true;
        }
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(FERROUS_UI_SOURCE_DIR "/tests/") + file));
        QObject *service = component.create();
        if (!service) {
            qWarning().noquote() << component.errorString();
            return false;
        }
        service->setParent(&engine);
        if (name == QStringLiteral("bridge")) {
            service->setProperty("globalSearchModel", QVariant::fromValue(new GlobalSearchResultsModel(service)));
        }
        context->setContextProperty(name, service);
        return true;
    };
    return install(QStringLiteral("bridge"), QStringLiteral("SmokeBridge.qml"))
        && install(QStringLiteral("tagEditor"), QStringLiteral("SmokeTagEditor.qml"))
        && install(QStringLiteral("itemProperties"), QStringLiteral("SmokeProperties.qml"));
}
