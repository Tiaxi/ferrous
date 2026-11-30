// SPDX-License-Identifier: GPL-3.0-or-later

#include "GlobalMenu.h"

#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#include <QGuiApplication>
#include <qqml.h>

const QString &GlobalMenu::registrarService() {
    static const QString service = QStringLiteral("com.canonical.AppMenu.Registrar");
    return service;
}

GlobalMenu::GlobalMenu(QObject *parent)
    : GlobalMenu(QDBusConnection::sessionBus(), QGuiApplication::platformName(), parent) {}

GlobalMenu::GlobalMenu(const QDBusConnection &bus, const QString &platformName, QObject *parent)
    : QObject(parent) {
    // KDE's platform theme makes no native menu bar while this is set.
    if (!platformExportsMenus(platformName) || qEnvironmentVariableIsSet("KDE_NO_GLOBAL_MENU")
        || !bus.isConnected()) {
        return;
    }
    // Watched first, so that a change after the lookup is not missed.
    m_watcher = new QDBusServiceWatcher(registrarService(), bus,
                                        QDBusServiceWatcher::WatchForRegistration
                                            | QDBusServiceWatcher::WatchForUnregistration,
                                        this);
    connect(m_watcher, &QDBusServiceWatcher::serviceRegistered, this, [this] { setAvailable(true); });
    connect(m_watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] { setAvailable(false); });
    if (QDBusConnectionInterface *interface = bus.interface()) {
        const QDBusReply<bool> registered = interface->isServiceRegistered(registrarService());
        m_available = registered.isValid() && registered.value();
    }
}

bool GlobalMenu::platformExportsMenus(const QString &platformName) {
    // "wayland", or "wayland-egl" when the plugin is chosen by its full name.
    return platformName.startsWith(QLatin1String("wayland")) || platformName == QLatin1String("xcb");
}

void GlobalMenu::registerQmlTypes() {
    qmlRegisterSingletonType<GlobalMenu>("FerrousUi", 1, 0, "GlobalMenu",
                                         [](QQmlEngine *, QJSEngine *) -> QObject * { return new GlobalMenu(); });
}

void GlobalMenu::setAvailable(bool available) {
    if (m_available == available) {
        return;
    }
    m_available = available;
    emit availableChanged();
}
