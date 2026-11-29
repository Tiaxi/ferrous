// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusConnection>
#include <QObject>
#include <QString>

class QDBusServiceWatcher;

// Whether a Global Menu takes the main window's menus: Plasma's Global
// Menu widget, or the title bar's menu button. QML has it as the FerrousUi
// singleton GlobalMenu, which the main window follows: while `available`,
// it gives its menus to a native menu bar, Qt.labs.platform's MenuBar, and
// hides its own (GlobalMenuBar.qml).
//
// Qt makes a native menu bar, which it exports over DBusMenu, when the
// session bus has the AppMenu registrar, as QGenericUnixTheme and KDE's
// platform theme decide (unless $KDE_NO_GLOBAL_MENU is set). Plasma's
// kded6 appmenu module registers it while a Global Menu is set up, and
// drops it when the last one is removed. Qt exports the menus of an X11 or
// Wayland window only: on another platform, offscreen as in the tests, Qt
// has no window to give them to.
//
// The registrar is looked up once as the singleton is made, so the window
// shows the right bar from its first frame: one bus round trip, the one Qt
// makes itself as it makes a native menu bar. It is watched after that,
// so a Global Menu set up or removed while Ferrous runs takes the menus or
// gives them back.
class GlobalMenu : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)

public:
    static const QString &registrarService();

    // On the session bus, for the app's platform.
    explicit GlobalMenu(QObject *parent = nullptr);
    // On `bus`, for windows of `platformName`, as tests have them.
    GlobalMenu(const QDBusConnection &bus, const QString &platformName, QObject *parent = nullptr);

    bool available() const { return m_available; }

    // Whether Qt exports the menus of a window of `platformName`.
    static bool platformExportsMenus(const QString &platformName);

    // Registers the singleton, one per engine, with the FerrousUi module.
    static void registerQmlTypes();

signals:
    void availableChanged();

private:
    void setAvailable(bool available);

    QDBusServiceWatcher *m_watcher = nullptr;
    bool m_available = false;
};
