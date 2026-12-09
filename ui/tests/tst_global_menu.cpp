// SPDX-License-Identifier: GPL-3.0-or-later

// Whether a Global Menu takes the menus (GlobalMenu.h), and the native menus
// the window then gives it (GlobalMenuBar.qml), on buses of the test's own:
// dbus-daemons it starts, which run no services, never the desktop's session
// bus. The AppMenu registrar is a name a second connection takes, as
// Plasma's kded6 module takes it while a Global Menu is set up.
//
// Qt exports the menus of X11 and Wayland windows only: offscreen, the test
// of the export skips. CI runs it under Xvfb.

#include <QApplication>
#include <QDBusConnection>
#include <QDBusArgument>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QKeySequence>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlListReference>
#include <QQmlProperty>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtTest/QtTest>

#include <algorithm>
#include <memory>
#include <utility>

#include "../src/GlobalMenu.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

// A folder for a bus's socket: in the temporary folder, or in /tmp when
// that one's path is too long for a socket's, under 108 bytes (scripts/
// run-tests.sh gives each test program a deep one).
QString socketFolderTemplate() {
    const QString name = QStringLiteral("/ferrous-bus-XXXXXX");
    const QString temp = QDir::tempPath();
    return (temp.toUtf8().size() + 32 < 100 ? temp : QStringLiteral("/tmp")) + name;
}

// A bus of the test's own, gone with it.
class PrivateBus {
public:
    PrivateBus() : m_dir(socketFolderTemplate()) {
        const QString daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"));
        if (daemon.isEmpty() || !m_dir.isValid()) {
            return;
        }
        m_address = QStringLiteral("unix:path=") + m_dir.filePath(QStringLiteral("bus"));
        // A session bus that starts no services: no desktop portal or
        // other service of the system's is run for a name the test asks
        // for.
        QFile config(m_dir.filePath(QStringLiteral("bus.conf")));
        if (!config.open(QIODevice::WriteOnly)) {
            m_address.clear();
            return;
        }
        config.write(QStringLiteral(
                         "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
                         "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
                         "<busconfig><type>session</type><listen>%1</listen><auth>EXTERNAL</auth>"
                         "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/>"
                         "<allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n")
                         .arg(m_address)
                         .toUtf8());
        config.close();
        m_daemon.setProgram(daemon);
        m_daemon.setArguments({QStringLiteral("--config-file=") + config.fileName(), QStringLiteral("--nofork"),
                               QStringLiteral("--nopidfile"), QStringLiteral("--print-address")});
        m_daemon.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        m_daemon.start();
        if (!m_daemon.waitForStarted(5000)) {
            m_address.clear();
            return;
        }
        // The daemon prints its address once it listens. Its socket's file
        // is there from bind(), before listen(): a connection made in
        // between was refused, and the registrar took no name (CI, #994).
        QDeadlineTimer deadline(5000);
        while (!m_daemon.canReadLine() && !deadline.hasExpired() && m_daemon.state() == QProcess::Running) {
            m_daemon.waitForReadyRead(static_cast<int>(std::max<qint64>(1, deadline.remainingTime())));
        }
        m_address = m_daemon.canReadLine() ? QString::fromUtf8(m_daemon.readLine()).trimmed() : QString();
    }
    ~PrivateBus() {
        for (const QString &name : std::as_const(m_connections)) {
            QDBusConnection::disconnectFromBus(name);
        }
        if (m_daemon.state() != QProcess::NotRunning) {
            m_daemon.terminate();
            m_daemon.waitForFinished(5000);
        }
    }
    PrivateBus(const PrivateBus &) = delete;
    PrivateBus &operator=(const PrivateBus &) = delete;

    bool isRunning() const { return !m_address.isEmpty(); }
    const QString &address() const { return m_address; }

    // A connection of its own, under `name`.
    QDBusConnection connect(const QString &name) {
        m_connections << name;
        return QDBusConnection::connectToBus(m_address, name);
    }

private:
    QTemporaryDir m_dir;
    QProcess m_daemon;
    QString m_address;
    QStringList m_connections;
};

QList<QObject *> listOf(QObject *object, const char *property) {
    QList<QObject *> objects;
    QQmlListReference list(object, property);
    for (qsizetype i = 0; i < list.count(); ++i) {
        objects.push_back(list.at(i));
    }
    return objects;
}

// A window's menu, and a native menu made from it, apart from a menu bar
// until the test puts it in one.
const char *const menuQml = R"(
import QtQuick
import QtQuick.Controls
import Qt.labs.platform as Platform
import "%1" as Components

Item {
    id: root

    ActionGroup { id: modes; exclusive: true }
    Action { id: firstAction; text: "&First"; shortcut: "Ctrl+1"; checkable: true; checked: true; ActionGroup.group: modes }
    Action { id: secondAction; text: "&Second"; shortcut: "Ctrl+2"; checkable: true; ActionGroup.group: modes }

    Menu {
        id: menu
        title: "&View"
        MenuItem { action: firstAction }
        MenuSeparator {}
        MenuItem { action: secondAction }
    }

    property Components.GlobalMenuBarMenu viewMenu: Components.GlobalMenuBarMenu {
        source: menu
    }
    property Platform.MenuBar bar: Platform.MenuBar {}

    function putInBar() {
        root.bar.insertMenu(0, root.viewMenu)
    }
}
)";

// The session bus of the test: a dbus-daemon of its own, made in main()
// before the application connects to one.
PrivateBus *sessionBus = nullptr;

// The AppMenu registrar, as kded6's appmenu module: it keeps the menu each
// X11 window registers. In a thread of its own: Qt registers a window's
// menu with a call it waits for on the UI thread.
class StubRegistrar : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.canonical.AppMenu.Registrar")

public:
    // The service and object path of `window`'s menu, empty if none.
    std::pair<QString, QString> menuOf(uint window) const {
        QMutexLocker locker(&m_mutex);
        return m_menus.value(window);
    }

public slots:
    void RegisterWindow(uint windowId, const QDBusObjectPath &menuObjectPath, const QDBusMessage &message) {
        QMutexLocker locker(&m_mutex);
        m_menus.insert(windowId, {message.service(), menuObjectPath.path()});
    }
    void UnregisterWindow(uint windowId) {
        QMutexLocker locker(&m_mutex);
        m_menus.remove(windowId);
    }

private:
    mutable QMutex m_mutex;
    QHash<uint, std::pair<QString, QString>> m_menus;
};

// An item of a DBusMenu layout, (ia{sv}av).
struct MenuLayout {
    int id = 0;
    QVariantMap properties;
    QList<MenuLayout> children;

    QString label() const { return properties.value(QStringLiteral("label")).toString(); }
    const MenuLayout *child(const QString &label) const {
        for (const MenuLayout &item : children) {
            if (item.label() == label) {
                return &item;
            }
        }
        return nullptr;
    }
};

MenuLayout readLayout(const QDBusArgument &argument) {
    MenuLayout item;
    argument.beginStructure();
    argument >> item.id >> item.properties;
    argument.beginArray();
    while (!argument.atEnd()) {
        QDBusVariant child;
        argument >> child;
        item.children << readLayout(qvariant_cast<QDBusArgument>(child.variant()));
    }
    argument.endArray();
    argument.endStructure();
    return item;
}

// A call to the test's own objects, made on another connection and waited
// for with the event loop running, so that the UI thread can answer it.
QDBusMessage callOwnObject(QDBusConnection &caller, const QString &path, const QString &interface,
                           const QString &method, const QVariantList &arguments) {
    QDBusMessage message = QDBusMessage::createMethodCall(QDBusConnection::sessionBus().baseService(), path,
                                                          interface, method);
    message.setArguments(arguments);
    QDBusPendingCall call = caller.asyncCall(message, 5000);
    QDeadlineTimer deadline(6000);
    while (!call.isFinished() && !deadline.hasExpired()) {
        QTest::qWait(10);
    }
    return call.reply();
}

// The layout of the menu at `path`, each top-level menu opened first, as the
// Global Menu opens them.
MenuLayout layoutAt(QDBusConnection &caller, const QString &path) {
    const QString dbusMenu = QStringLiteral("com.canonical.dbusmenu");
    const QVariantList whole{0, -1, QStringList()};
    QDBusMessage reply = callOwnObject(caller, path, dbusMenu, QStringLiteral("GetLayout"), whole);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() != 2) {
        return {};
    }
    for (const MenuLayout &menu : readLayout(qvariant_cast<QDBusArgument>(reply.arguments().at(1))).children) {
        callOwnObject(caller, path, dbusMenu, QStringLiteral("AboutToShow"), {menu.id});
    }
    reply = callOwnObject(caller, path, dbusMenu, QStringLiteral("GetLayout"), whole);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() != 2) {
        return {};
    }
    return readLayout(qvariant_cast<QDBusArgument>(reply.arguments().at(1)));
}

// The paths under /MenuBar that the test's own connection exports.
QStringList exportedMenuBars(QDBusConnection &caller) {
    const QDBusMessage reply = callOwnObject(caller, QStringLiteral("/MenuBar"),
                                             QStringLiteral("org.freedesktop.DBus.Introspectable"),
                                             QStringLiteral("Introspect"), {});
    QStringList paths;
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
        return paths;
    }
    static const QRegularExpression node(QStringLiteral("<node name=\"([^\"]+)\""));
    auto matches = node.globalMatch(reply.arguments().constFirst().toString());
    while (matches.hasNext()) {
        paths << QStringLiteral("/MenuBar/") + matches.next().captured(1);
    }
    return paths;
}

// A window with menus, as the main window's, and its native menu bar,
// made as Main.qml makes it: with no parent, for the window.
const char *const windowQml = R"(
import QtQuick
import QtQuick.Controls
import "%1" as Components

ApplicationWindow {
    id: root
    width: 320
    height: 200
    visible: true
    property var nativeBar: null

    ActionGroup { id: modes; exclusive: true }
    Action { id: openAction; text: "&Open…"; shortcut: "Ctrl+O"; icon.name: "document-open" }
    Action { id: aboutAction; text: "&About"; icon.source: "%2" }
    Action { id: quitAction; text: "&Quit"; enabled: false }
    Action { id: firstAction; objectName: "first"; text: "&First"; shortcut: "Ctrl+1"; checkable: true; checked: true; ActionGroup.group: modes }
    Action { id: secondAction; objectName: "second"; text: "&Second"; shortcut: "Ctrl+2"; checkable: true; ActionGroup.group: modes }

    menuBar: MenuBar {
        Menu {
            title: "&File"
            MenuItem { action: openAction }
            MenuItem { action: aboutAction }
            MenuSeparator {}
            MenuItem { action: quitAction }
        }
        Menu {
            title: "&View"
            MenuItem { action: firstAction }
            MenuItem { action: secondAction }
        }
    }

    Component {
        id: nativeComponent
        Components.GlobalMenuBar {}
    }

    function makeNativeBar() {
        root.nativeBar = nativeComponent.createObject(null, { source: root.menuBar, window: root })
    }
    function dropNativeBar() {
        root.nativeBar.destroy()
        root.nativeBar = null
    }
}
)";

} // namespace

class GlobalMenuTest : public QObject {
    Q_OBJECT

private slots:
    void init();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void cleanup();
    void takesTheMenusWhileTheRegistrarIsThere();
    void takesTheMenusFromTheStartWhenTheRegistrarIsThere();
    void takesTheMenusOnlyOfXcbAndWaylandWindows_data();
    void takesTheMenusOnlyOfXcbAndWaylandWindows();
    void kdeNoGlobalMenuKeepsTheMenus();
    void noBusKeepsTheMenus();
    // First: Qt looks for the registrar once, as it makes its first
    // native menu bar.
    void windowsMenusGoToTheGlobalMenuOverDBusMenu();
    void nativeMenuTakesItsItemsOnceInItsMenuBar();
};

void GlobalMenuTest::init() {
    qunsetenv("KDE_NO_GLOBAL_MENU");
}

void GlobalMenuTest::cleanup() {
    qunsetenv("KDE_NO_GLOBAL_MENU");
}

void GlobalMenuTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// None at first; set up, and removed, while the app runs.
void GlobalMenuTest::takesTheMenusWhileTheRegistrarIsThere() {
    PrivateBus bus;
    QVERIFY2(bus.isRunning(), "dbus-daemon did not start");
    GlobalMenu menu(bus.connect(QStringLiteral("app")), QStringLiteral("wayland"));
    QVERIFY(!menu.available());
    QSignalSpy changed(&menu, &GlobalMenu::availableChanged);

    QDBusConnection registrar = bus.connect(QStringLiteral("registrar"));
    QVERIFY(registrar.isConnected());
    QVERIFY(registrar.registerService(GlobalMenu::registrarService()));
    QTRY_VERIFY(menu.available());
    QCOMPARE(changed.count(), 1);

    QVERIFY(registrar.unregisterService(GlobalMenu::registrarService()));
    QTRY_VERIFY(!menu.available());
    QCOMPARE(changed.count(), 2);

    // A registrar that comes back takes the menus again.
    QVERIFY(registrar.registerService(GlobalMenu::registrarService()));
    QTRY_VERIFY(menu.available());
}

// The window's first frame has the bar it keeps: no wait for the bus.
void GlobalMenuTest::takesTheMenusFromTheStartWhenTheRegistrarIsThere() {
    PrivateBus bus;
    QVERIFY2(bus.isRunning(), "dbus-daemon did not start");
    QDBusConnection registrar = bus.connect(QStringLiteral("registrar"));
    QVERIFY(registrar.registerService(GlobalMenu::registrarService()));
    GlobalMenu menu(bus.connect(QStringLiteral("app")), QStringLiteral("xcb"));
    QVERIFY(menu.available());
}

void GlobalMenuTest::takesTheMenusOnlyOfXcbAndWaylandWindows_data() {
    QTest::addColumn<QString>("platform");
    QTest::addColumn<bool>("available");
    QTest::newRow("xcb") << QStringLiteral("xcb") << true;
    QTest::newRow("wayland") << QStringLiteral("wayland") << true;
    QTest::newRow("wayland-egl") << QStringLiteral("wayland-egl") << true;
    // Qt has no window to give the menus to: they stay in the window's bar.
    QTest::newRow("offscreen") << QStringLiteral("offscreen") << false;
    QTest::newRow("minimal") << QStringLiteral("minimal") << false;
}

void GlobalMenuTest::takesTheMenusOnlyOfXcbAndWaylandWindows() {
    QFETCH(QString, platform);
    QFETCH(bool, available);
    PrivateBus bus;
    QVERIFY2(bus.isRunning(), "dbus-daemon did not start");
    QDBusConnection registrar = bus.connect(QStringLiteral("registrar"));
    QVERIFY(registrar.registerService(GlobalMenu::registrarService()));
    GlobalMenu menu(bus.connect(QStringLiteral("app")), platform);
    QCOMPARE(menu.available(), available);
    QCOMPARE(GlobalMenu::platformExportsMenus(platform), available);
}

// KDE's platform theme makes no native menu bar while it is set.
void GlobalMenuTest::kdeNoGlobalMenuKeepsTheMenus() {
    PrivateBus bus;
    QVERIFY2(bus.isRunning(), "dbus-daemon did not start");
    QDBusConnection registrar = bus.connect(QStringLiteral("registrar"));
    QVERIFY(registrar.registerService(GlobalMenu::registrarService()));
    qputenv("KDE_NO_GLOBAL_MENU", "1");
    GlobalMenu menu(bus.connect(QStringLiteral("app")), QStringLiteral("wayland"));
    QVERIFY(!menu.available());
}

void GlobalMenuTest::noBusKeepsTheMenus() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QDBusConnection none = QDBusConnection::connectToBus(
        QStringLiteral("unix:path=") + dir.filePath(QStringLiteral("no-bus")), QStringLiteral("none"));
    QVERIFY(!none.isConnected());
    GlobalMenu menu(none, QStringLiteral("wayland"));
    QVERIFY(!menu.available());
    QDBusConnection::disconnectFromBus(QStringLiteral("none"));
}

// With a registrar, the window's menus are exported over DBusMenu: an X11
// window's are registered with the registrar, and a Wayland window's are
// named to the compositor. The Global Menu reads them, with their words,
// mnemonics, shortcuts, marks and whether they can act, and a click on one
// triggers its action. Gone, the native bar takes them back.
void GlobalMenuTest::windowsMenusGoToTheGlobalMenuOverDBusMenu() {
    if (!GlobalMenu::platformExportsMenus(QGuiApplication::platformName())) {
        QSKIP("Qt exports the menus of X11 and Wayland windows only; CI runs this under Xvfb");
    }
    QVERIFY(sessionBus != nullptr && sessionBus->isRunning());
    QThread registrarThread;
    StubRegistrar registrar;
    registrar.moveToThread(&registrarThread);
    registrarThread.start();
    const auto stopThread = qScopeGuard([&] {
        registrarThread.quit();
        registrarThread.wait();
    });
    QDBusConnection registrarBus = sessionBus->connect(QStringLiteral("session-registrar"));
    QVERIFY(registrarBus.registerObject(QStringLiteral("/com/canonical/AppMenu/Registrar"), &registrar,
                                        QDBusConnection::ExportAllSlots));
    QVERIFY(registrarBus.registerService(GlobalMenu::registrarService()));
    QDBusConnection reader = sessionBus->connect(QStringLiteral("session-reader"));
    QVERIFY(reader.isConnected());
    // The app's own lookup, on the session bus.
    GlobalMenu globalMenu;
    QVERIFY(globalMenu.available());

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QString::fromUtf8(windowQml)
                          .arg(QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/components")).toString(),
                               QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR
                                                                  "/assets/icons/hicolor/16x16/apps/ferrous.svg"))
                                   .toString())
                          .toUtf8(),
                      QUrl());
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(root.get(), "makeNativeBar"));

    QStringList paths;
    QTRY_VERIFY((paths = exportedMenuBars(reader)).size() == 1);
    const QString path = paths.constFirst();
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        const auto menu = registrar.menuOf(static_cast<uint>(window->winId()));
        QCOMPARE(menu.first, QDBusConnection::sessionBus().baseService());
        QCOMPARE(menu.second, path);
    }

    MenuLayout layout = layoutAt(reader, path);
    QCOMPARE(layout.children.size(), 2);
    QCOMPARE(layout.children.at(0).label(), QStringLiteral("_File"));
    QCOMPARE(layout.children.at(1).label(), QStringLiteral("_View"));
    const MenuLayout &file = layout.children.at(0);
    QCOMPARE(file.children.size(), 4);
    const MenuLayout *open = file.child(QStringLiteral("_Open…"));
    QVERIFY(open != nullptr);
    QCOMPARE(qdbus_cast<QList<QStringList>>(open->properties.value(QStringLiteral("shortcut"))),
             (QList<QStringList>{{QStringLiteral("Control"), QStringLiteral("O")}}));
    QCOMPARE(open->properties.value(QStringLiteral("icon-name")).toString(), QStringLiteral("document-open"));
    // A glyph of a file of its own goes as the image itself.
    const MenuLayout *about = file.child(QStringLiteral("_About"));
    QVERIFY(about != nullptr);
    QVERIFY(!about->properties.value(QStringLiteral("icon-data")).toByteArray().isEmpty());
    QCOMPARE(file.children.at(2).properties.value(QStringLiteral("type")).toString(), QStringLiteral("separator"));
    const MenuLayout *quit = file.child(QStringLiteral("_Quit"));
    QVERIFY(quit != nullptr);
    QCOMPARE(quit->properties.value(QStringLiteral("enabled"), true).toBool(), false);
    const MenuLayout &view = layout.children.at(1);
    const MenuLayout *first = view.child(QStringLiteral("_First"));
    const MenuLayout *second = view.child(QStringLiteral("_Second"));
    QVERIFY(first != nullptr && second != nullptr);
    QCOMPARE(first->properties.value(QStringLiteral("toggle-type")).toString(), QStringLiteral("radio"));
    QCOMPARE(first->properties.value(QStringLiteral("toggle-state")).toInt(), 1);
    QCOMPARE(second->properties.value(QStringLiteral("toggle-state")).toInt(), 0);

    // A click in the Global Menu triggers the action, and the marks follow.
    QObject *secondAction = root->findChild<QObject *>(QStringLiteral("second"));
    QVERIFY(secondAction != nullptr);
    const QDBusMessage clicked = callOwnObject(
        reader, path, QStringLiteral("com.canonical.dbusmenu"), QStringLiteral("Event"),
        {second->id, QStringLiteral("clicked"), QVariant::fromValue(QDBusVariant(0)), 0U});
    QCOMPARE(clicked.type(), QDBusMessage::ReplyMessage);
    QTRY_VERIFY(secondAction->property("checked").toBool());
    layout = layoutAt(reader, path);
    QCOMPARE(layout.children.value(1).child(QStringLiteral("_Second"))->properties.value(QStringLiteral("toggle-state")).toInt(), 1);
    QCOMPARE(layout.children.value(1).child(QStringLiteral("_First"))->properties.value(QStringLiteral("toggle-state")).toInt(), 0);

    // Without the Global Menu, the native bar goes, and its menus with it.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "dropNativeBar"));
    QTRY_VERIFY(exportedMenuBars(reader).isEmpty());
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        QVERIFY(registrar.menuOf(static_cast<uint>(window->winId())).second.isEmpty());
    }
    registrarBus.unregisterObject(QStringLiteral("/com/canonical/AppMenu/Registrar"));
    QVERIFY(registrarBus.unregisterService(GlobalMenu::registrarService()));
}

// A native menu takes its items only once it is in its menu bar, whose
// handle (a DBusMenu bar under a Global Menu) its items then take theirs
// from. Items added before kept the handles of the widgets' fallback, which
// the menu bar's DBusMenu took for its own as it took the menu, and Qt
// crashed: seen on KWin with a registrar, where Qt makes a DBusMenu bar.
// Offscreen, as here, it makes none.
void GlobalMenuTest::nativeMenuTakesItsItemsOnceInItsMenuBar() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QString::fromUtf8(menuQml)
                          .arg(QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/components")).toString())
                          .toUtf8(),
                      QUrl());
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *nativeMenu = qvariant_cast<QObject *>(root->property("viewMenu"));
    auto *nativeBar = qvariant_cast<QObject *>(root->property("bar"));
    QVERIFY(nativeMenu != nullptr && nativeBar != nullptr);
    QCOMPARE(nativeMenu->property("title").toString(), QStringLiteral("&View"));
    QVERIFY(listOf(nativeMenu, "items").isEmpty());

    QVERIFY(QMetaObject::invokeMethod(root.get(), "putInBar"));
    QCOMPARE(qvariant_cast<QObject *>(nativeMenu->property("menuBar")), nativeBar);
    const QList<QObject *> items = listOf(nativeMenu, "items");
    QCOMPARE(items.size(), 3);
    QCOMPARE(items.at(0)->property("text").toString(), QStringLiteral("&First"));
    QCOMPARE(QKeySequence(items.at(0)->property("shortcut").toString()), QKeySequence(QStringLiteral("Ctrl+1")));
    QVERIFY(items.at(0)->property("checked").toBool());
    QVERIFY(items.at(1)->property("separator").toBool());
    QCOMPARE(items.at(2)->property("text").toString(), QStringLiteral("&Second"));
    QVERIFY(!items.at(2)->property("checked").toBool());
    auto *group = qvariant_cast<QObject *>(items.at(0)->property("group"));
    QVERIFY(group != nullptr && group->property("exclusive").toBool());
    QCOMPARE(qvariant_cast<QObject *>(items.at(2)->property("group")), group);
}

int main(int argc, char **argv) {
    // No desktop's platform theme but the app's controls style and Breeze's
    // icons, which the exported menus name; offscreen unless a platform is
    // chosen; and a session bus of the test's own, there before the
    // application connects to one.
    useOffscreenPlatformByDefault(argc, argv);
    isolateFromDesktopSessionWithAppLook();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    PrivateBus bus;
    if (!bus.isRunning()) {
        qCritical("dbus-daemon did not start");
        return 1;
    }
    qputenv("DBUS_SESSION_BUS_ADDRESS", bus.address().toUtf8());
    // A QApplication, as the app's: a native menu without a menu bar's
    // handle takes the widgets' fallback handle, as the app's did.
    QApplication app(argc, argv);
    sessionBus = &bus;
    GlobalMenuTest test;
    const int result = QTest::qExec(&test, argc, argv);
    sessionBus = nullptr;
    return result;
}

#include "tst_global_menu.moc"
