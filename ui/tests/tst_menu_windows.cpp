// SPDX-License-Identifier: GPL-3.0-or-later

// The menus as windows of their own (#642) on KWin, with real input:
// tests/run_under_kwin.sh runs this program in a nested, headless KWin of
// its own, and it drives KWin's pointer and keyboard through KWin's
// fake-input protocol (KWinFakeInput.h). Elsewhere every test skips; the
// offscreen tests of menu windows are in tst_ui_menus.cpp.
//
// KWin places a menu's window and decides whether it shows at all, so what
// these tests check comes from KWin: its own image of its screen
// (org.kde.KWin.ScreenShot2) shows what the menu's window draws where the
// menu belongs. Qt's idea of where a popup window is plays no part, nor
// do the pointer's events: Qt hands an open popup those of its other
// windows.

#include <QApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusUnixFileDescriptor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <qqml.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include "../src/DiagnosticsLogView.h"
#include "../src/GlobalMenu.h"
#include "../src/InputModality.h"
#include "../src/LevelMeterItem.h"
#include "../src/Localization.h"
#include "../src/SpectrogramItem.h"
#include "../src/StandardKeys.h"
#include "../src/WaveformEditorItem.h"
#include "../src/WaveformItem.h"
#include "../src/WindowPresence.h"
#include "KWinFakeInput.h"
#include "TestItems.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

// An area of KWin's screen, as KWin shows it (org.kde.KWin.ScreenShot2,
// which run_under_kwin.sh's .desktop file lets this program call), in
// logical px; null on failure, with `error` saying why. Called by the
// program whose windows KWin shows, KWin 6.8's image was black, while
// another program's capture at the same moment had the windows, so the
// tests ask a process of their own: captureScreenArea().
QImage captureScreenAreaHere(const QRect &area, QString *error) {
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        *error = QStringLiteral("pipe: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return {};
    }
    QDBusMessage reply;
    {
        // The message holds a copy of the pipe's end, which KWin's
        // closing then would not end.
        QDBusMessage call = QDBusMessage::createMethodCall(QStringLiteral("org.kde.KWin"),
                                                           QStringLiteral("/org/kde/KWin/ScreenShot2"),
                                                           QStringLiteral("org.kde.KWin.ScreenShot2"),
                                                           QStringLiteral("CaptureArea"));
        call << area.x() << area.y() << static_cast<uint>(area.width()) << static_cast<uint>(area.height())
             << QVariantMap{{QStringLiteral("native-resolution"), true}}
             << QVariant::fromValue(QDBusUnixFileDescriptor(fds[1]));
        // The app goes on drawing meanwhile: KWin captures its next frame.
        QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(call, 5000);
        if (!QTest::qWaitFor([&]() { return pending.isFinished(); }, 6000)) {
            ::close(fds[0]);
            ::close(fds[1]);
            *error = QStringLiteral("KWin's CaptureArea did not answer in 6 s");
            return {};
        }
        reply = pending.reply();
    }
    ::close(fds[1]);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
        ::close(fds[0]);
        *error = QStringLiteral("KWin's CaptureArea: %1").arg(reply.errorMessage());
        return {};
    }
    // KWin writes the pixels after its reply, and closes the pipe.
    QByteArray data;
    char chunk[65536];
    const QDeadlineTimer deadline(5000);
    for (;;) {
        pollfd readable{fds[0], POLLIN, 0};
        const int ready = ::poll(&readable, 1, 0);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready == 0 && !deadline.hasExpired()) {
            QTest::qWait(5);
            continue;
        }
        if (ready <= 0) {
            ::close(fds[0]);
            *error = QStringLiteral("KWin's CaptureArea sent %1 bytes in 5 s, and no end").arg(data.size());
            return {};
        }
        const ssize_t n = ::read(fds[0], chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        data.append(chunk, static_cast<qsizetype>(n));
    }
    ::close(fds[0]);
    const QVariantMap results = qdbus_cast<QVariantMap>(reply.arguments().constFirst());
    const int width = results.value(QStringLiteral("width")).toInt();
    const int height = results.value(QStringLiteral("height")).toInt();
    const int stride = results.value(QStringLiteral("stride")).toInt();
    const auto format = static_cast<QImage::Format>(results.value(QStringLiteral("format")).toInt());
    if (width <= 0 || height <= 0 || stride <= 0 || data.size() < qsizetype(stride) * height) {
        *error = QStringLiteral("KWin's CaptureArea gave %1 bytes for %2x%3").arg(data.size()).arg(width).arg(height);
        return {};
    }
    return QImage(reinterpret_cast<const uchar *>(data.constData()), width, height, stride, format)
        .convertToFormat(QImage::Format_RGB32);
}

constexpr char kCaptureOption[] = "--capture-screen-area";

// Whether this program runs in run_under_kwin.sh's own KWin and session
// bus, which set FERROUS_KWIN_RUN.
bool underPrivateKWin() {
    return !qEnvironmentVariableIsEmpty("FERROUS_KWIN_RUN");
}

// captureScreenAreaHere() in a process of its own, this program with
// kCaptureOption, which writes the image to a file.
QImage captureScreenArea(const QRect &area, const QString &folder, QString *error) {
    const QString path = QDir(folder).filePath(QStringLiteral("capture.png"));
    QFile::remove(path);
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QCoreApplication::applicationFilePath(),
                  {QString::fromLatin1(kCaptureOption), QString::number(area.x()), QString::number(area.y()),
                   QString::number(area.width()), QString::number(area.height()), path});
    if (!QTest::qWaitFor([&]() { return process.state() == QProcess::NotRunning; }, 15000)) {
        process.kill();
        process.waitForFinished();
        *error = QStringLiteral("the capture did not finish in 15 s");
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        *error = QStringLiteral("the capture failed: %1").arg(QString::fromLocal8Bit(process.readAll()).trimmed());
        return {};
    }
    return QImage(path).convertToFormat(QImage::Format_RGB32);
}

// The process captureScreenArea() starts: kCaptureOption x y width height
// path.
int captureMain(int argc, char **argv) {
    if (!underPrivateKWin()) {
        fprintf(stderr, "%s runs only under run_under_kwin.sh\n", kCaptureOption);
        return 2;
    }
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() != 7) {
        fprintf(stderr, "usage: %s x y width height path\n", kCaptureOption);
        return 2;
    }
    QString error;
    const QImage image = captureScreenAreaHere(
        QRect(args.at(2).toInt(), args.at(3).toInt(), args.at(4).toInt(), args.at(5).toInt()), &error);
    if (image.isNull() || !image.save(args.at(6))) {
        fprintf(stderr, "%s\n", qPrintable(error.isEmpty() ? QStringLiteral("cannot write the image") : error));
        return 1;
    }
    return 0;
}

// Where the image `window` best matches `screen`, an area of the screen
// at `screenAt`, within `margin` px of `at`: the offset from `at`, and the
// mean difference there, per colour channel. The window's edges are left
// out, where its corners are rounded and the screen shows what is under
// them.
struct Match {
    QPoint offset;
    double difference = std::numeric_limits<double>::max();
};

Match bestMatch(const QImage &screen, QPoint screenAt, const QImage &window, QPoint at, int margin) {
    constexpr int edge = 6;
    Match best;
    for (int dy = -margin; dy <= margin; ++dy) {
        for (int dx = -margin; dx <= margin; ++dx) {
            qint64 sum = 0;
            qint64 count = 0;
            for (int y = edge; y < window.height() - edge; y += 2) {
                const auto *want = reinterpret_cast<const QRgb *>(window.constScanLine(y));
                const int sy = at.y() + y + dy - screenAt.y();
                if (sy < 0 || sy >= screen.height()) {
                    continue;
                }
                const auto *got = reinterpret_cast<const QRgb *>(screen.constScanLine(sy));
                for (int x = edge; x < window.width() - edge; x += 2) {
                    const int sx = at.x() + x + dx - screenAt.x();
                    if (sx < 0 || sx >= screen.width()) {
                        continue;
                    }
                    sum += std::abs(qRed(want[x]) - qRed(got[sx])) + std::abs(qGreen(want[x]) - qGreen(got[sx]))
                        + std::abs(qBlue(want[x]) - qBlue(got[sx]));
                    ++count;
                }
            }
            const double difference = count > 0 ? double(sum) / double(count * 3) : best.difference;
            if (difference < best.difference) {
                best = {QPoint(dx, dy), difference};
            }
        }
    }
    return best;
}

// Where KWin's pointer last moved in one of the app's windows: the window
// and the point in it.
class PointerLog : public QObject {
public:
    PointerLog() { QCoreApplication::instance()->installEventFilter(this); }
    ~PointerLog() override { QCoreApplication::instance()->removeEventFilter(this); }
    PointerLog(const PointerLog &) = delete;
    PointerLog &operator=(const PointerLog &) = delete;

    int count() const { return m_count; }
    QWindow *window() const { return m_window; }
    QPointF position() const { return m_position; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        auto *window = qobject_cast<QWindow *>(watched);
        if (window == nullptr) {
            return false;
        }
        // Not Enter: Qt sends an open popup one of its own, at the point
        // of the screen it takes the pointer to be at.
        if (event->type() == QEvent::MouseMove) {
            note(window, static_cast<QMouseEvent *>(event)->position());
        }
        return false;
    }

private:
    void note(QWindow *window, QPointF position) {
        m_window = window;
        m_position = position;
        ++m_count;
    }

    QPointer<QWindow> m_window;
    QPointF m_position;
    int m_count = 0;
};

QObject *bridgeOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiBridge"));
}

QObject *menuBarOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("menuBar"));
}

QQuickItem *menuBarItemAt(QObject *menuBar, int index) {
    QQuickItem *item = nullptr;
    QMetaObject::invokeMethod(menuBar, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index));
    return item;
}

QObject *menuBarMenuAt(QObject *menuBar, int index) {
    QQmlListReference menus(menuBar, "menus");
    return index < menus.count() ? menus.at(index) : nullptr;
}

QQuickItem *menuItemAt(QObject *menu, int index) {
    QQuickItem *item = nullptr;
    QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index));
    return item;
}

// The window a menu's items are in.
// The rows of `menu` that are highlighted, by index.
QList<int> highlightedRows(QObject *menu) {
    QList<int> rows;
    for (int i = 0;; ++i) {
        QQuickItem *item = menuItemAt(menu, i);
        if (item == nullptr) {
            return rows;
        }
        if (item->property("highlighted").toBool()) {
            rows << i;
        }
    }
}

QQuickWindow *menuWindowOf(QObject *menu) {
    auto *content = qvariant_cast<QQuickItem *>(menu->property("contentItem"));
    return content != nullptr ? content->window() : nullptr;
}

QQuickItem *viewRow(QQuickWindow *window, const char *viewName, int index) {
    QQuickItem *view = named(window, viewName);
    QQuickItem *row = nullptr;
    if (view != nullptr) {
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
    }
    return row;
}

QVariantList sampleQueueRows(int count) {
    QVariantList rows;
    for (int i = 0; i < count; ++i) {
        rows.push_back(QVariantMap{
            {QStringLiteral("title"), QStringLiteral("Track %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("Artist %1").arg(i)},
            {QStringLiteral("album"), QStringLiteral("Album")},
            {QStringLiteral("lengthText"), QStringLiteral("1:00")},
            {QStringLiteral("path"), QStringLiteral("/music/%1.flac").arg(i)},
        });
    }
    return rows;
}

QString describePoint(QPointF point) {
    return QStringLiteral("%1,%2").arg(point.x()).arg(point.y());
}

// A window with menus as the app makes them (AppMenu.qml): a menu bar of
// two menus, two context menus over two halves of the window, and a
// context menu with two submenus.
QByteArray menusWindowQml() {
    return QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    id: window
    width: 480
    height: 300
    visible: true
    property alias left: left
    property alias right: right
    property alias leftMenu: leftMenu
    property alias rightMenu: rightMenu
    property alias nestedMenu: nestedMenu
    property alias firstSubmenu: firstSubmenu
    property alias secondSubmenu: secondSubmenu
    property int picked: 0
    property string pickedText

    menuBar: MenuBar {
        Components.AppMenu {
            title: "&File"
            MenuItem { text: "&Open" }
            MenuItem { text: "&Save" }
        }
        Components.AppMenu {
            title: "&Edit"
            MenuItem { text: "&Copy" }
            MenuItem { text: "&Paste" }
        }
    }

    MouseArea {
        id: left
        x: 0
        width: parent.width / 2
        height: parent.height
        acceptedButtons: Qt.RightButton
        onClicked: mouse => (mouse.modifiers & Qt.ShiftModifier ? nestedMenu : leftMenu)
            .popupAt(left, mouse.x, mouse.y)
    }

    MouseArea {
        id: right
        x: parent.width / 2
        width: parent.width / 2
        height: parent.height
        acceptedButtons: Qt.RightButton
        onClicked: mouse => rightMenu.popupAt(right, mouse.x, mouse.y)
    }

    Components.AppMenu {
        id: leftMenu
        objectName: "leftMenu"
        MenuItem { text: "&Copy" }
        MenuItem { text: "&Paste" }
    }

    Components.AppMenu {
        id: rightMenu
        objectName: "rightMenu"
        MenuItem { text: "&Cut" }
        MenuItem { text: "&Delete" }
    }

    Components.AppMenu {
        id: nestedMenu
        objectName: "nestedMenu"
        MenuItem { text: "&Plain" }
        Components.AppMenu {
            id: firstSubmenu
            objectName: "firstSubmenu"
            title: "&First"
            MenuItem { text: "First &One"; onTriggered: { ++window.picked; window.pickedText = text } }
            MenuItem { text: "First &Two"; onTriggered: { ++window.picked; window.pickedText = text } }
        }
        Components.AppMenu {
            id: secondSubmenu
            objectName: "secondSubmenu"
            title: "&Second"
            MenuItem { text: "Second &One"; onTriggered: { ++window.picked; window.pickedText = text } }
            MenuItem { text: "Second &Two"; onTriggered: { ++window.picked; window.pickedText = text } }
        }
    }
}
)QML");
}

} // namespace

class MenuWindowsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void menuBarMenusOpenUnderTheirTitles();
    void hoverMovesBetweenTheMenuBarsMenus();
    void contextMenuOpensAtThePointerWhileTheLastOneCloses();
    void queueMenuOpensAtThePointerEachTime();
    void submenusOpenBesideTheirItemAndSwitch();
    void pointerOpensMenusWithNoRowHighlighted();

private:
    // The point of the screen where the window's (0, 0) is, from where
    // KWin's pointer moves in it. Only for a window with no popup open: Qt
    // gives an open popup the pointer's events of its other windows.
    std::optional<QPointF> originOf(QQuickWindow *window);
    // KWin's pointer to `point` of the screen.
    bool pointTo(QPointF point);
    // Checks that KWin shows `window`, a menu's, at `origin` of the screen:
    // KWin's own image of the screen there is what the window draws.
    void verifyShownAt(QQuickWindow *window, QPointF origin, const char *what);
    void verifyClosedAndBackInWindow(QObject *menu, QQuickWindow *window);
    // Closes `menu` with a left click at `point` of the screen, outside
    // it, and checks that `window` has the keyboard back.
    void verifyClosedByClickAt(QObject *menu, QQuickWindow *window, QPointF point);
    std::unique_ptr<QObject> loadMenusWindow(QQmlEngine &engine);

    KWinFakeInput m_input;
    QTemporaryDir m_captures;
    bool m_connected = false;
    QString m_skipReason;
    std::unique_ptr<PointerLog> m_pointer;
};

void MenuWindowsTest::initTestCase() {
    startCapturingMessages();
    FerrousLocalization::setUpApplicationDomain();
    FerrousLocalization::registerQmlTypes();
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");
    qmlRegisterType<WaveformItem>("FerrousUi", 1, 0, "WaveformItem");
    qmlRegisterType<WaveformEditorItem>("FerrousUi", 1, 0, "WaveformEditorItem");
    qmlRegisterType<DiagnosticsLogView>("FerrousUi", 1, 0, "DiagnosticsLogView");
    qmlRegisterType<LevelMeterItem>("FerrousUi", 1, 0, "LevelMeterItem");
    qmlRegisterType<WindowPresence>("FerrousUi", 1, 0, "WindowPresence");
    InputModality::registerQmlTypes();
    GlobalMenu::registerQmlTypes();
    StandardKeys::registerQmlTypes();
    m_pointer = std::make_unique<PointerLog>();
    // Only in run_under_kwin.sh's KWin: never the desktop's compositor.
    if (QGuiApplication::platformName() != QLatin1String("wayland") || !underPrivateKWin()) {
        m_skipReason = QStringLiteral("needs KWin: run under tests/run_under_kwin.sh");
        return;
    }
    QVERIFY(m_captures.isValid());
    if (!m_input.connectToCompositor()) {
        // Under KWin, input that cannot be sent is a failure, not a skip.
        QFAIL(qPrintable(m_input.error()));
    }
    m_connected = true;
}

void MenuWindowsTest::init() {
    clearCapturedMessages();
}

void MenuWindowsTest::cleanup() {
    const QString messages = takeCapturedMessagesText();
    QVERIFY2(messages.isEmpty(), qPrintable(messages));
}

void MenuWindowsTest::cleanupTestCase() {
    m_pointer.reset();
    stopCapturingMessages();
}

void MenuWindowsTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

bool MenuWindowsTest::pointTo(QPointF point) {
    if (!m_input.moveTo(point)) {
        qWarning("%s", qPrintable(m_input.error()));
        return false;
    }
    // KWin has sent the app its events when it answers; the app takes
    // them in as it goes on.
    QTest::qWait(50);
    return true;
}

std::optional<QPointF> MenuWindowsTest::originOf(QQuickWindow *window) {
    // KWin places windows at the screen's top left (run_under_kwin.sh's
    // kwinrc), so the middle of the window's size is in it, past any title
    // bar. A pointer that enters a window first moves in it only on its
    // next move, so the pointer moves on until it does.
    const QSize size = window->size();
    for (int attempt = 0; attempt < 4; ++attempt) {
        const int before = m_pointer->count();
        const QPointF point(size.width() / 2.0 + attempt * 7, size.height() / 2.0 + attempt * 5);
        if (!pointTo(point)) {
            return std::nullopt;
        }
        if (QTest::qWaitFor([&]() { return m_pointer->count() > before; }, 1000) && m_pointer->window() == window) {
            return point - m_pointer->position();
        }
    }
    return std::nullopt;
}

void MenuWindowsTest::verifyShownAt(QQuickWindow *window, QPointF origin, const char *what) {
    QVERIFY2(window != nullptr, what);
    QTRY_VERIFY2(window->isExposed(), what);
    // Where KWin's screen shows what the menu's window draws, near where it
    // should be.
    constexpr int margin = 16;
    const QSize size = window->size();
    // (KWin's capture of an area partly off its screen is black.)
    const QRect area = QRect(origin.toPoint() - QPoint(margin, margin), size + QSize(2 * margin, 2 * margin))
                           .intersected(window->screen()->geometry());
    QString error;
    Match match;
    // KWin maps a popup after Qt has shown it, and fades it in. The menu
    // can change what it draws once it has opened, too, as a row lights
    // under the pointer. So each image of KWin's screen is compared with
    // what the window draws as it is taken.
    const bool shown = QTest::qWaitFor(
        [&]() {
            const QImage drawn = window->grabWindow().convertToFormat(QImage::Format_RGB32);
            if (drawn.size() != size) {
                error = QStringLiteral("%1: its window drew %2x%3, not %4x%5")
                            .arg(QLatin1String(what)).arg(drawn.width()).arg(drawn.height())
                            .arg(size.width()).arg(size.height());
                return true;
            }
            const QImage screen = captureScreenArea(area, m_captures.path(), &error);
            if (screen.isNull()) {
                return true;
            }
            match = bestMatch(screen, area.topLeft(), drawn, origin.toPoint(), margin);
            return match.difference <= 4 && match.offset.manhattanLength() <= 2;
        },
        3000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY2(match.difference <= 4,
             qPrintable(QStringLiteral("%1: KWin's screen shows its window nowhere within %2 px of %3 (the "
                                       "closest is %4 px off, %5 apart per channel)")
                            .arg(QLatin1String(what)).arg(margin).arg(describePoint(origin))
                            .arg(describePoint(match.offset)).arg(match.difference)));
    QVERIFY2(shown,
             qPrintable(QStringLiteral("%1 shows at %2 of the screen, not at %3")
                            .arg(QLatin1String(what), describePoint(origin + match.offset), describePoint(origin))));
}

void MenuWindowsTest::verifyClosedAndBackInWindow(QObject *menu, QQuickWindow *window) {
    QVERIFY(m_input.key(KWinFakeInput::KeyEscape));
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(QGuiApplication::focusWindow() == window);
}

// Unlike Escape, a click needs no keyboard in the menu's window. A menu
// that opens as the last one closes can show without it on a busy machine:
// Qt's Wayland plugin then leaves the keyboard with the window under the
// menu (#898), and Escape never reaches the menu.
void MenuWindowsTest::verifyClosedByClickAt(QObject *menu, QQuickWindow *window, QPointF point) {
    QVERIFY(pointTo(point));
    QVERIFY(m_input.click(KWinFakeInput::LeftButton));
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(QGuiApplication::focusWindow() == window);
}

std::unique_ptr<QObject> MenuWindowsTest::loadMenusWindow(QQmlEngine &engine) {
    QQmlComponent component(&engine);
    component.setData(menusWindowQml(),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/MenuWindowsTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    if (root == nullptr) {
        qWarning("%s", qPrintable(component.errorString()));
        return root;
    }
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    if (window == nullptr || !QTest::qWaitForWindowExposed(window)) {
        return nullptr;
    }
    window->requestActivate();
    if (!QTest::qWaitForWindowActive(window)) {
        return nullptr;
    }
    return root;
}

// Each menu of the main window's menu bar, clicked through KWin, shows
// under its title, and Escape closes it and gives the window back the
// keyboard.
void MenuWindowsTest::menuBarMenusOpenUnderTheirTitles() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    MainWindowFixture main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the main window");
    QObject *menuBar = menuBarOf(window);
    QVERIFY(menuBar != nullptr);
    const int count = menuBar->property("count").toInt();
    QCOMPARE(count, 6);
    for (int i = 0; i < count; ++i) {
        QQuickItem *title = menuBarItemAt(menuBar, i);
        QObject *menu = menuBarMenuAt(menuBar, i);
        QVERIFY(title != nullptr && menu != nullptr);
        const QString name = menu->property("title").toString();
        QVERIFY(pointTo(*origin + sceneRect(title).center()));
        QVERIFY(m_input.click(KWinFakeInput::LeftButton));
        QTRY_VERIFY2(menu->property("opened").toBool(), qPrintable(name));
        QQuickWindow *menuWindow = menuWindowOf(menu);
        QVERIFY2(menuWindow != nullptr && menuWindow != window, qPrintable(name));
        verifyShownAt(menuWindow, *origin + sceneRect(title).bottomLeft(), qPrintable(name));
        verifyClosedAndBackInWindow(menu, window);
    }
}

// With a menu of the menu bar open, the pointer on another title opens
// that one, and it stays: a menu window opened while another still showed
// was made its child, and closed with it (#642).
void MenuWindowsTest::hoverMovesBetweenTheMenuBarsMenus() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    MainWindowFixture main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the main window");
    QObject *menuBar = menuBarOf(window);
    QVERIFY(menuBar != nullptr);
    const int count = menuBar->property("count").toInt();
    QVERIFY(count >= 3);

    QVERIFY(pointTo(*origin + sceneRect(menuBarItemAt(menuBar, 0)).center()));
    QVERIFY(m_input.click(KWinFakeInput::LeftButton));
    QTRY_VERIFY(menuBarMenuAt(menuBar, 0)->property("opened").toBool());

    // Right along the bar, then back to the first.
    QList<int> order;
    for (int i = 1; i < count; ++i) {
        order << i;
    }
    for (int i = count - 2; i >= 0; --i) {
        order << i;
    }
    int open = 0;
    for (int i : order) {
        QQuickItem *title = menuBarItemAt(menuBar, i);
        QObject *menu = menuBarMenuAt(menuBar, i);
        QObject *last = menuBarMenuAt(menuBar, open);
        const QString name = menu->property("title").toString();
        QVERIFY(pointTo(*origin + sceneRect(title).center()));
        QTRY_VERIFY2(menu->property("opened").toBool(), qPrintable(name));
        QTRY_VERIFY2(!last->property("visible").toBool(), qPrintable(last->property("title").toString()));
        // Longer than any fade out of the style's.
        QTest::qWait(400);
        QVERIFY2(menu->property("opened").toBool(), qPrintable(name + QStringLiteral(" closed by itself")));
        verifyShownAt(menuWindowOf(menu), *origin + sceneRect(title).bottomLeft(), qPrintable(name));
        open = i;
    }
    // On the menu bar, past its last title.
    const QRectF lastTitle = sceneRect(menuBarItemAt(menuBar, count - 1));
    verifyClosedByClickAt(menuBarMenuAt(menuBar, open), window,
                          *origin + QPointF(lastTitle.right() + 40, lastTitle.center().y()));
}

// A context menu opens where the right button clicked, and a right click
// elsewhere while it shows opens the next one there: the one menu again,
// or another. On Wayland the next was made the closing one's child, and
// never showed (#642).
void MenuWindowsTest::contextMenuOpensAtThePointerWhileTheLastOneCloses() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    QQmlEngine engine;
    std::unique_ptr<QObject> root = loadMenusWindow(engine);
    QVERIFY(root != nullptr);
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the window");
    auto *left = qvariant_cast<QQuickItem *>(root->property("left"));
    auto *right = qvariant_cast<QQuickItem *>(root->property("right"));
    QObject *leftMenu = qvariant_cast<QObject *>(root->property("leftMenu"));
    QObject *rightMenu = qvariant_cast<QObject *>(root->property("rightMenu"));
    QVERIFY(left != nullptr && right != nullptr && leftMenu != nullptr && rightMenu != nullptr);

    struct Click {
        QQuickItem *area;
        QObject *menu;
        QPointF at;
    };
    // Each away from where the last menu shows, down and right of its
    // point.
    const QList<Click> clicks{
        {left, leftMenu, QPointF(120, 150)},
        {left, leftMenu, QPointF(40, 60)},
        {right, rightMenu, QPointF(20, 200)},
        {left, leftMenu, QPointF(30, 20)},
        {right, rightMenu, QPointF(100, 30)},
    };
    QObject *last = nullptr;
    for (const Click &click : clicks) {
        const QPointF point = *origin + click.area->mapToScene(click.at);
        const QString what = click.menu->objectName() + QStringLiteral(" at ") + describePoint(click.at);
        QVERIFY(pointTo(point));
        // The menu opened again, not the last one still open.
        QSignalSpy opened(click.menu, SIGNAL(opened()));
        QVERIFY(m_input.click(KWinFakeInput::RightButton));
        if (last != nullptr && last != click.menu) {
            QTRY_VERIFY2(!last->property("visible").toBool(), qPrintable(what));
        }
        QTRY_VERIFY2(opened.count() == 1, qPrintable(what));
        QTest::qWait(400);
        QVERIFY2(click.menu->property("opened").toBool(), qPrintable(what + QStringLiteral(" closed by itself")));
        verifyShownAt(menuWindowOf(click.menu), point, qPrintable(what));
        last = click.menu;
    }
    // Left of the last menu, which opens down and right of its point.
    verifyClosedByClickAt(last, window, *origin + left->mapToScene(QPointF(20, 280)));
}

// The queue's menu, at each row the right button clicks, twice in a row.
void MenuWindowsTest::queueMenuOpensAtThePointerEachTime() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    MainWindowFixture main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(6));
    bridge->setProperty("queueLength", 6);
    QQuickItem *lower = nullptr;
    QQuickItem *upper = nullptr;
    QTRY_VERIFY((lower = viewRow(window, "playlistView", 4)) != nullptr);
    QTRY_VERIFY((upper = viewRow(window, "playlistView", 1)) != nullptr);
    QObject *menu = window->findChild<QObject *>(QStringLiteral("playlistContextMenu"));
    QVERIFY(menu != nullptr);
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the main window");
    // Each point is outside the menu the last one opened, which opens down
    // and right of it: above it, then left of it.
    for (const auto &[row, x] : {std::pair{lower, 160.0}, std::pair{upper, 60.0}, std::pair{lower, 20.0}}) {
        const QPointF at = sceneRect(row).topLeft() + QPointF(x, row->height() / 2);
        QVERIFY(pointTo(*origin + at));
        // The last one closes, and the menu opens again.
        QSignalSpy opened(menu, SIGNAL(opened()));
        QVERIFY(m_input.click(KWinFakeInput::RightButton));
        QTRY_VERIFY2(opened.count() == 1, "the queue's menu did not open");
        QTest::qWait(400);
        QVERIFY2(menu->property("opened").toBool(), "the queue's menu closed by itself");
        verifyShownAt(menuWindowOf(menu), *origin + at, "the queue's menu");
    }
    // On the menu bar, past its last title.
    QObject *menuBar = menuBarOf(window);
    QVERIFY(menuBar != nullptr);
    const QRectF lastTitle = sceneRect(menuBarItemAt(menuBar, menuBar->property("count").toInt() - 1));
    verifyClosedByClickAt(menu, window, *origin + QPointF(lastTitle.right() + 40, lastTitle.center().y()));
}

// A submenu opens beside its item as the pointer rests on it, the next
// submenu's item closes it and opens that one, and a click on a submenu's
// item picks it once and closes every menu.
void MenuWindowsTest::submenusOpenBesideTheirItemAndSwitch() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    QQmlEngine engine;
    std::unique_ptr<QObject> root = loadMenusWindow(engine);
    QVERIFY(root != nullptr);
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the window");
    auto *left = qvariant_cast<QQuickItem *>(root->property("left"));
    QObject *menu = qvariant_cast<QObject *>(root->property("nestedMenu"));
    QObject *first = qvariant_cast<QObject *>(root->property("firstSubmenu"));
    QObject *second = qvariant_cast<QObject *>(root->property("secondSubmenu"));
    QVERIFY(left != nullptr && menu != nullptr && first != nullptr && second != nullptr);

    const QPointF point = *origin + left->mapToScene(QPointF(40, 30));
    QVERIFY(pointTo(point));
    QVERIFY(m_input.pressKey(KWinFakeInput::KeyLeftShift));
    QVERIFY(m_input.click(KWinFakeInput::RightButton));
    QVERIFY(m_input.releaseKey(KWinFakeInput::KeyLeftShift));
    QTRY_VERIFY(menu->property("opened").toBool());
    QQuickWindow *menuWindow = menuWindowOf(menu);
    verifyShownAt(menuWindow, point, "the menu");

    // Beside its item, from the item's top, where Qt asks KWin to put it.
    const auto besideItem = [&](int index) {
        const QRectF itemRect = sceneRect(menuItemAt(menu, index));
        return point + QPointF(itemRect.right(), itemRect.top());
    };
    const auto openSubmenu = [&](int index, QObject *submenu, QObject *other) {
        QQuickItem *item = menuItemAt(menu, index);
        QVERIFY(item != nullptr);
        QVERIFY(pointTo(point + sceneRect(item).center()));
        const QString name = submenu->objectName();
        QTRY_VERIFY2(submenu->property("opened").toBool(), qPrintable(name));
        QTRY_VERIFY2(!other->property("visible").toBool(), qPrintable(other->objectName()));
        QTest::qWait(400);
        QVERIFY2(submenu->property("opened").toBool(), qPrintable(name + QStringLiteral(" closed by itself")));
        QQuickWindow *submenuWindow = menuWindowOf(submenu);
        QVERIFY(submenuWindow != nullptr && submenuWindow != menuWindow);
        verifyShownAt(submenuWindow, besideItem(index), qPrintable(name));
    };
    for (const auto &[index, submenu, other] : {std::tuple{1, first, second}, std::tuple{2, second, first},
                                                std::tuple{1, first, second}, std::tuple{2, second, first}}) {
        openSubmenu(index, submenu, other);
        if (QTest::currentTestFailed()) {
            return;
        }
    }

    // A click on the second item of the submenu that shows: into the
    // submenu, along its item's row from the menu, then down to the item.
    QQuickItem *firstItem = menuItemAt(second, 0);
    QQuickItem *item = menuItemAt(second, 1);
    QVERIFY(firstItem != nullptr && item != nullptr);
    QVERIFY(pointTo(besideItem(2) + sceneRect(firstItem).center()));
    QVERIFY(pointTo(besideItem(2) + sceneRect(item).center()));
    QVERIFY(m_input.click(KWinFakeInput::LeftButton));
    QTRY_COMPARE(root->property("picked").toInt(), 1);
    QCOMPARE(root->property("pickedText").toString(), QStringLiteral("Second &Two"));
    QTRY_VERIFY(!second->property("visible").toBool());
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(window->isActive());
    QTest::qWait(200);
    QCOMPARE(root->property("picked").toInt(), 1);
}


// A menu opened with the pointer highlights no row until the pointer moves
// onto one (#900), and the first arrow key then highlights the first row.
// Qt learns where KWin put a menu's window only after it has shown, and
// had it where it last showed, or at the screen's top left the first time:
// the click that opened the menu bar's first menu, or a context menu near
// the window's top left or inside the last one's place, was taken as the
// pointer over the menu's first rows, which stayed highlighted.
void MenuWindowsTest::pointerOpensMenusWithNoRowHighlighted() {
    if (!m_connected) {
        QSKIP(qPrintable(m_skipReason));
    }
    QQmlEngine engine;
    std::unique_ptr<QObject> root = loadMenusWindow(engine);
    QVERIFY(root != nullptr);
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    const std::optional<QPointF> origin = originOf(window);
    QVERIFY2(origin.has_value(), "KWin's pointer never reached the window");
    QObject *menuBar = qvariant_cast<QObject *>(root->property("menuBar"));
    auto *left = qvariant_cast<QQuickItem *>(root->property("left"));
    QObject *leftMenu = qvariant_cast<QObject *>(root->property("leftMenu"));
    QVERIFY(menuBar != nullptr && left != nullptr && leftMenu != nullptr);

    // Shown where KWin put it, drawn, and with the keyboard: what is under
    // the pointer has been hovered.
    const auto verifyNoRowHighlighted = [&](QObject *menu, QPointF at, const char *what) {
        QTRY_VERIFY2(menu->property("opened").toBool(), what);
        QQuickWindow *menuWindow = menuWindowOf(menu);
        verifyShownAt(menuWindow, at, what);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY2(QGuiApplication::focusWindow() == menuWindow, what);
        // The render loop may swap frames on a thread of its own, so they
        // are counted on this one.
        QObject receiver;
        int frames = 0;
        QObject::connect(menuWindow, &QQuickWindow::frameSwapped, &receiver, [&frames]() { ++frames; },
                         Qt::QueuedConnection);
        menuWindow->update();
        QTRY_VERIFY2(frames >= 1, what);
        QVERIFY2(highlightedRows(menu).isEmpty(),
                 qPrintable(QStringLiteral("%1 opened with row %2 highlighted")
                                .arg(QLatin1String(what)).arg(highlightedRows(menu).value(0))));
        QCOMPARE(menu->property("currentIndex").toInt(), -1);
    };

    // The menu bar's first menu, opened the first time, then the pointer
    // on its second row.
    for (int index : {0, 1}) {
        QQuickItem *title = menuBarItemAt(menuBar, index);
        QObject *menu = menuBarMenuAt(menuBar, index);
        QVERIFY(title != nullptr && menu != nullptr);
        QVERIFY(pointTo(*origin + sceneRect(title).center()));
        QVERIFY(m_input.click(KWinFakeInput::LeftButton));
        const QPointF at = *origin + sceneRect(title).bottomLeft();
        verifyNoRowHighlighted(menu, at, index == 0 ? "the first menu of the menu bar" : "its second menu");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem *second = menuItemAt(menu, 1);
        QVERIFY(second != nullptr);
        QVERIFY(pointTo(at + sceneRect(second).center()));
        QTRY_COMPARE(highlightedRows(menu), QList<int>{1});
        verifyClosedAndBackInWindow(menu, window);
    }

    // A context menu near the window's top left, opened the first time;
    // then one inside the last one's place, and the first arrow key.
    const QPointF first = *origin + left->mapToScene(QPointF(40, 20));
    QVERIFY(pointTo(first));
    QVERIFY(m_input.click(KWinFakeInput::RightButton));
    verifyNoRowHighlighted(leftMenu, first + QPointF(0, 1), "the first context menu");
    if (QTest::currentTestFailed()) {
        return;
    }
    verifyClosedAndBackInWindow(leftMenu, window);
    const QPointF next = first + QPointF(30, 20);
    QVERIFY(pointTo(next));
    QVERIFY(m_input.click(KWinFakeInput::RightButton));
    verifyNoRowHighlighted(leftMenu, next + QPointF(0, 1), "the next context menu");
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(m_input.key(KWinFakeInput::KeyDown));
    QTRY_COMPARE(highlightedRows(leftMenu), QList<int>{0});
    verifyClosedAndBackInWindow(leftMenu, window);
}

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], kCaptureOption) == 0) {
        return captureMain(argc, argv);
    }
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    // Settings, data and caches of the test's own.
    QTemporaryDir fixtures;
    if (!fixtures.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(fixtures.filePath(QStringLiteral("config-dirs"))));
    qputenv("XDG_DATA_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("data"))));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("cache"))));
    // Under run_under_kwin.sh, the run's own session bus, with KWin's
    // screenshots; otherwise a session bus that is not there. Neither has
    // an AppMenu registrar, so the menus stay in the window.
    if (!underPrivateKWin()) {
        qputenv("DBUS_SESSION_BUS_ADDRESS",
                "unix:path=" + QFile::encodeName(fixtures.filePath(QStringLiteral("no-session-bus"))));
    }
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    MenuWindowsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_menu_windows.moc"
