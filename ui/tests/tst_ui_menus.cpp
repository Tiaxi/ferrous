// SPDX-License-Identifier: GPL-3.0-or-later

// The menus of #373: the menu bar's menus with their words, icons, shortcuts
// and order; the Repeat and Visualization headings, which are text the
// pointer and the keyboard pass over; the radios, which follow the backend
// and the plot's mode switch; the items that turn off when they cannot act;
// the window's shortcuts, each taken once; the context menus of the
// queue and the library; and the menus as windows of their own, which
// reach past a small window (#480).

#include <QAccessible>
#include <QApplication>
#include <QColor>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFont>
#include <QFontMetricsF>
#include <QKeySequence>
#include <QMutex>
#include <QMutexLocker>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlListReference>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QShortcutEvent>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtMath>
#include <QtTest/QtTest>
#include <qqml.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <tuple>
#include <vector>

#include "../src/DiagnosticsLogView.h"
#include "../src/GlobalMenu.h"
#include "../src/InputModality.h"
#include "../src/LevelMeterItem.h"
#include "../src/LibraryTreeModel.h"
#include "../src/Localization.h"
#include "../src/SpectrogramItem.h"
#include "../src/StandardKeys.h"
#include "../src/WaveformEditorItem.h"
#include "../src/WaveformItem.h"
#include "../src/WindowPresence.h"
#include "TestColor.h"
#include "TestItems.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

// The window the tests load, at a size that shows every pane.
MainWindowOptions wideWindow() {
    MainWindowOptions options;
    options.width = 1600;
    options.height = 1000;
    return options;
}

QObject *bridgeOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiBridge"));
}

QObject *child(QQuickWindow *window, const char *name) {
    return window->findChild<QObject *>(QString::fromLatin1(name));
}

// The first text item under `root` that shows `text`.
QQuickItem *textItem(QQuickItem *root, const QString &text) {
    if (root == nullptr) {
        return nullptr;
    }
    if (root->inherits("QQuickText") && root->property("text").toString() == text) {
        return root;
    }
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *found = textItem(child, text)) {
            return found;
        }
    }
    return nullptr;
}

QObject *menuBarOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("menuBar"));
}

QList<QObject *> menusOf(QQuickWindow *window) {
    QList<QObject *> menus;
    QQmlListReference list(menuBarOf(window), "menus");
    for (qsizetype i = 0; i < list.count(); ++i) {
        menus.push_back(list.at(i));
    }
    return menus;
}

QList<QQuickItem *> menuItems(QObject *menu) {
    QList<QQuickItem *> items;
    const int count = menu->property("count").toInt();
    for (int i = 0; i < count; ++i) {
        QQuickItem *item = nullptr;
        QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, i));
        items.push_back(item);
    }
    return items;
}

QString withoutMnemonic(QString text) {
    text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    text.remove(QLatin1Char('&'));
    text.replace(QStringLiteral("\x01"), QStringLiteral("&"));
    return text;
}

// The warnings captured so far that hold `text`, which it leaves for
// cleanup() to take.
QStringList capturedMessagesContaining(const QString &text) {
    QMutexLocker locker(&capturedMessageMutex());
    return capturedMessages().filter(text);
}

// A shortcut as text, from a string or a standard key.
QString shortcutText(const QVariant &shortcut) {
    if (!shortcut.isValid() || shortcut.isNull()) {
        return {};
    }
    if (shortcut.typeId() == QMetaType::Int) {
        return QKeySequence(static_cast<QKeySequence::StandardKey>(shortcut.toInt())).toString();
    }
    return QKeySequence(shortcut.toString()).toString();
}

// The shortcut `action`'s menu items show: a ShortcutAction's first
// binding, which the window takes for it, or a plain action's own.
QVariant shownShortcut(QObject *action) {
    const QVariant primary = action->property("primaryKeyBinding");
    return primary.isValid() ? primary : action->property("shortcut");
}

QString standardKey(QKeySequence::StandardKey key) {
    return QKeySequence(key).toString();
}

QString iconOf(QQuickItem *item) {
    const QString name = QQmlProperty::read(item, QStringLiteral("icon.name")).toString();
    return name.isEmpty() ? QQmlProperty::read(item, QStringLiteral("icon.source")).toUrl().toString() : name;
}

// What a menu shows, one row each: "sep", "heading|Repeat", or
// "kind|text|shortcut|icon", where kind is item, check, radio or hint (an
// item that shows a key it does not take). Hidden items are left out.
QStringList rowsOf(QObject *menu) {
    QStringList rows;
    // A closed menu's items are all hidden; an open one's, only those it
    // leaves out.
    const bool menuShown = menu->property("visible").toBool();
    for (QQuickItem *item : menuItems(menu)) {
        if (item == nullptr) {
            rows << QStringLiteral("null");
            continue;
        }
        if (menuShown && !item->isVisible()) {
            continue;
        }
        if (item->inherits("QQuickMenuSeparator")) {
            rows << QStringLiteral("sep");
            continue;
        }
        if (item->property("isHeading").toBool()) {
            rows << QStringLiteral("heading|") + item->property("text").toString();
            continue;
        }
        QString kind = QStringLiteral("item");
        QString shortcut;
        auto *action = qvariant_cast<QObject *>(item->property("action"));
        if (action != nullptr) {
            shortcut = shortcutText(shownShortcut(action));
        }
        if (item->property("keyHint").isValid()) {
            kind = QStringLiteral("hint");
            shortcut = item->property("keyHint").toString();
        }
        if (item->property("checkable").toBool()) {
            auto *indicator = qvariant_cast<QQuickItem *>(item->property("indicator"));
            kind = indicator != nullptr && indicator->property("elementType").toString() == QStringLiteral("radiobutton")
                ? QStringLiteral("radio")
                : QStringLiteral("check");
        }
        rows << QStringLiteral("%1|%2|%3|%4")
                    .arg(kind, withoutMnemonic(item->property("text").toString()), shortcut, iconOf(item));
    }
    return rows;
}

QObject *menuNamed(QQuickWindow *window, const char *objectName) {
    for (QObject *menu : menusOf(window)) {
        if (menu->objectName() == QLatin1String(objectName)) {
            return menu;
        }
    }
    return nullptr;
}

QQuickItem *menuItemWithText(QObject *menu, const QString &text) {
    for (QQuickItem *item : menuItems(menu)) {
        if (item != nullptr && withoutMnemonic(item->property("text").toString()) == text) {
            return item;
        }
    }
    return nullptr;
}

int indexOfItem(QObject *menu, QQuickItem *item) {
    return static_cast<int>(menuItems(menu).indexOf(item));
}

// Every action of the window, in the order declared.
QList<QObject *> actionsOf(QQuickWindow *window) {
    QList<QObject *> actions;
    for (QObject *object : window->findChildren<QObject *>()) {
        if (object->inherits("QQuickAction")) {
            actions.push_back(object);
        }
    }
    return actions;
}

// The native menu bar the window gives its menus to while a Global Menu
// takes them, or null.
QObject *globalMenuBarOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("globalMenuBar"));
}

QList<QObject *> listOf(QObject *object, const char *property) {
    QList<QObject *> objects;
    QQmlListReference list(object, property);
    for (qsizetype i = 0; i < list.count(); ++i) {
        objects.push_back(list.at(i));
    }
    return objects;
}

// Picks a native menu item as Qt does when the Global Menu activates it:
// the item turns its own mark, then triggers.
void pickNativeItem(QObject *item) {
    QMetaObject::invokeMethod(item, "toggle");
    QMetaObject::invokeMethod(item, "triggered");
}

// Title Case as KDE writes it: every word capitalized but the short words
// in the middle, and names as they are spelled.
bool isTitleCase(const QString &text) {
    static const QStringList small{QStringLiteral("a"), QStringLiteral("an"), QStringLiteral("and"),
                                   QStringLiteral("as"), QStringLiteral("at"), QStringLiteral("by"),
                                   QStringLiteral("for"), QStringLiteral("from"), QStringLiteral("in"),
                                   QStringLiteral("of"), QStringLiteral("on"), QStringLiteral("or"),
                                   QStringLiteral("the"), QStringLiteral("to"), QStringLiteral("with")};
    QString plain = text;
    plain.remove(QChar(0x2026));
    const QStringList words = plain.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < words.size(); ++i) {
        const QString &word = words.at(i);
        if (i > 0 && small.contains(word)) {
            continue;
        }
        if (!word.at(0).isUpper() && word != QStringLiteral("iTunes")) {
            return false;
        }
    }
    return true;
}

template <typename T>
void appendLe(QByteArray &out, T value) {
    const T little = qToLittleEndian(value);
    out.append(reinterpret_cast<const char *>(&little), static_cast<int>(sizeof(T)));
}

void appendUtf8(QByteArray &out, const QString &value) {
    const QByteArray utf8 = value.toUtf8();
    appendLe<quint32>(out, static_cast<quint32>(utf8.size()));
    out.append(utf8);
}

const QString kTrackPath = QStringLiteral("/music/Artist A/Album A/02.flac");
const QString kArtistKey = QStringLiteral("artist|Artist A");
const QString kRootKey = QStringLiteral("root|/music");
const QString kAlbumKey = QStringLiteral("album|Artist A|Album A");
const QString kSectionKey = QStringLiteral("section|Artist A|Album A|CD2");

// An artist with an album of one track, in the bridge's tree format.
QByteArray artistAlbumTrackTree(bool underFolder = false, bool inSection = false) {
    struct Row {
        quint8 rowType;
        quint16 depth;
        quint32 trackNumber;
        quint32 childCount;
        qint32 year;
        QString title;
        QString key;
        QString path;
        QString trackPath;
    };
    QList<Row> rows{
        {1, 0, 0, 1, 0, QStringLiteral("Artist A (1)"), kArtistKey, QStringLiteral("/music/Artist A"), {}},
        {2, 1, 0, 1, 2005, QStringLiteral("Album A"), kAlbumKey, QStringLiteral("/music/Artist A/Album A"), {}},
        {4, 2, 2, 0, 0, QStringLiteral("Second"), QStringLiteral("track|") + kTrackPath, kTrackPath, kTrackPath},
    };
    // In a subfolder of the album, such as a disc's.
    if (inSection) {
        rows[2].depth += 1;
        rows.insert(2, {3, 2, 0, 1, 0, QStringLiteral("CD2"), kSectionKey, QStringLiteral("/music/Artist A/Album A/CD2"),
                        {}});
    }
    // Under a library folder's row, as with more than one folder.
    if (underFolder) {
        for (Row &row : rows) {
            ++row.depth;
        }
        rows.prepend({0, 0, 0, 1, 0, QStringLiteral("Shelf"), kRootKey, QStringLiteral("/music"), {}});
    }
    QByteArray out;
    appendLe<quint32>(out, static_cast<quint32>(rows.size()));
    for (const Row &row : rows) {
        out.append(static_cast<char>(row.rowType));
        appendLe<quint16>(out, row.depth);
        appendLe<qint32>(out, -1);
        appendLe<quint32>(out, row.trackNumber);
        appendLe<quint32>(out, row.childCount);
        appendLe<qint32>(out, row.year);
        appendUtf8(out, row.title);
        appendUtf8(out, row.key);
        appendUtf8(out, QStringLiteral("Artist A"));
        appendUtf8(out, row.path);
        appendUtf8(out, QString());
        appendLe<quint64>(out, 0);
        appendUtf8(out, row.trackPath);
        appendLe<quint32>(out, row.trackPath.isEmpty() ? 0 : 1);
        if (!row.trackPath.isEmpty()) {
            appendUtf8(out, row.trackPath);
        }
    }
    return out;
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

// The row of the view `viewName` at `index`, as the view shows it.
QQuickItem *viewRow(QQuickWindow *window, const char *viewName, int index) {
    QQuickItem *view = named(window, viewName);
    QQuickItem *row = nullptr;
    if (view != nullptr) {
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
    }
    return row;
}

QObject *visibleMenu(QQuickWindow *window, const QString &objectName) {
    for (QObject *menu : window->findChildren<QObject *>(objectName)) {
        if (menu->property("visible").toBool()) {
            return menu;
        }
    }
    return nullptr;
}

void rightClick(QQuickWindow *window, QQuickItem *item) {
    const QPoint at = sceneRect(item).center().toPoint();
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, at);
}

// The menu bar's title at `index`, its delegate.
QQuickItem *menuBarItemAt(QObject *menuBar, int index) {
    QQuickItem *item = nullptr;
    QMetaObject::invokeMethod(menuBar, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index));
    return item;
}

QQuickItem *childNamed(QQuickItem *root, const char *name) {
    const QList<QQuickItem *> found = itemsNamed(root, QString::fromLatin1(name));
    return found.isEmpty() ? nullptr : found.first();
}

// The colours of a Breeze scheme that UiPalette reads, from Breeze's
// .colors files: window, view, text, inactive text and accent.
struct Scheme {
    const char *window;
    const char *view;
    const char *text;
    const char *inactiveText;
    const char *highlight;
};

const Scheme kBreezeDark{"#202326", "#141618", "#fcfcfc", "#a1a9b1", "#3daee9"};
const Scheme kBreezeLight{"#eff0f1", "#ffffff", "#232629", "#707d8a", "#3daee9"};

// A window in `scheme` whose menu bar has Main.qml's titles, File and Edit.
QByteArray menuBarHarnessQml(const Scheme &scheme) {
    return QStringLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "components" as Components

ApplicationWindow {
    id: window
    width: 600
    height: 300
    visible: true
    palette.window: "%1"
    palette.base: "%2"
    palette.text: "%3"
    palette.windowText: "%3"
    property alias tokens: tokens

    Item {
        Kirigami.Theme.inherit: false
        Kirigami.Theme.textColor: "%3"
        Kirigami.Theme.disabledTextColor: "%4"
        Kirigami.Theme.highlightColor: "%5"

        Components.UiPalette {
            id: tokens
            windowRoot: window
        }
    }

    menuBar: MenuBar {
        objectName: "harnessMenuBar"
        // The scheme's window colour, which Breeze's Header set has.
        Kirigami.Theme.backgroundColor: "%1"
        delegate: Components.AppMenuBarItem {
            uiPalette: tokens
        }
        Components.AppMenu {
            objectName: "harnessFileMenu"
            title: "&File"
            MenuItem { text: "&Open" }
        }
        Components.AppMenu {
            objectName: "harnessEditMenu"
            title: "&Edit"
            MenuItem { text: "&Undo" }
        }
    }
}
)QML")
        .arg(QLatin1String(scheme.window), QLatin1String(scheme.view), QLatin1String(scheme.text),
             QLatin1String(scheme.inactiveText), QLatin1String(scheme.highlight))
        .toUtf8();
}
// `scheme` as Plasma gives it to the application while it lasts, the
// Kirigami theme's colour sets too: the desktop style's theme takes its
// colours from the KDE colour scheme that KDE_COLOR_SCHEME_PATH names, not
// from the palette, so a menu, a window of its own, has the scheme's
// colours only so. From a scheme file of its own.
class AppColorScheme {
public:
    explicit AppColorScheme(const Scheme &scheme)
        : m_before(qApp->property(kSchemePath)), m_palette(QGuiApplication::palette()) {
        const QString path = m_dir.filePath(QStringLiteral("Test.colors"));
        QFile file(path);
        if (!m_dir.isValid() || !file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return;
        }
        const auto rgb = [](const char *name) {
            const QColor color(QLatin1String{name});
            return QStringLiteral("%1,%2,%3").arg(color.red()).arg(color.green()).arg(color.blue()).toUtf8();
        };
        const auto group = [&](const char *name, const char *background) {
            file.write(QByteArrayLiteral("[Colors:") + name + QByteArrayLiteral("]\nBackgroundNormal=")
                       + rgb(background) + QByteArrayLiteral("\nBackgroundAlternate=") + rgb(background)
                       + QByteArrayLiteral("\nForegroundNormal=") + rgb(scheme.text)
                       + QByteArrayLiteral("\nForegroundInactive=") + rgb(scheme.inactiveText)
                       + QByteArrayLiteral("\nDecorationFocus=") + rgb(scheme.highlight)
                       + QByteArrayLiteral("\nDecorationHover=") + rgb(scheme.highlight) + QByteArrayLiteral("\n\n"));
        };
        group("Window", scheme.window);
        group("View", scheme.view);
        group("Button", scheme.window);
        group("Header", scheme.window);
        group("Tooltip", scheme.window);
        file.write(QByteArrayLiteral("[Colors:Selection]\nBackgroundNormal=") + rgb(scheme.highlight)
                   + QByteArrayLiteral("\nForegroundNormal=252,252,252\n"));
        file.close();
        qApp->setProperty(kSchemePath, path);
        // The theme follows the scheme at a change of the palette.
        QPalette palette = m_palette;
        palette.setColor(QPalette::Window, QColor(QLatin1String{scheme.window}));
        palette.setColor(QPalette::Base, QColor(QLatin1String{scheme.view}));
        palette.setColor(QPalette::Text, QColor(QLatin1String{scheme.text}));
        palette.setColor(QPalette::WindowText, QColor(QLatin1String{scheme.text}));
        QGuiApplication::setPalette(palette);
        m_set = true;
    }
    ~AppColorScheme() {
        qApp->setProperty(kSchemePath, m_before);
        QGuiApplication::setPalette(m_palette);
    }
    Q_DISABLE_COPY_MOVE(AppColorScheme)
    bool isSet() const { return m_set; }

private:
    static constexpr const char *kSchemePath = "KDE_COLOR_SCHEME_PATH";
    QTemporaryDir m_dir;
    QVariant m_before;
    QPalette m_palette;
    bool m_set = false;
};

// A window in `scheme` with a dialog's combo box whose choices have
// descriptions, as Configure's ReplayGain modes do.
QByteArray describedComboHarnessQml(const Scheme &scheme) {
    return QStringLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "components" as Components

ApplicationWindow {
    id: window
    width: 600
    height: 400
    visible: true
    palette.window: "%1"
    palette.base: "%2"
    palette.text: "%3"
    palette.windowText: "%3"
    color: "%1"
    property alias tokens: tokens
    property alias combo: combo

    Item {
        anchors.fill: parent
        Kirigami.Theme.inherit: false
        Kirigami.Theme.backgroundColor: "%1"
        Kirigami.Theme.textColor: "%3"
        Kirigami.Theme.disabledTextColor: "%4"
        Kirigami.Theme.highlightColor: "%5"
        Kirigami.Theme.focusColor: "%5"

        Components.UiPalette {
            id: tokens
            windowRoot: window
        }

        Components.DialogComboBox {
            id: combo
            objectName: "harnessDescribedComboBox"
            x: 20
            y: 20
            width: 360
            uiPalette: tokens
            model: ["Off", "Track gain", "Album gain", "Auto"]
            descriptions: ["Plays the files as they are", "Plays each track at a similar loudness",
                           "Levels each album and keeps its tracks’ differences",
                           "Album gain, or track gain when shuffle picks the track"]
        }
    }
}
)QML")
        .arg(QLatin1String(scheme.window), QLatin1String(scheme.view), QLatin1String(scheme.text),
             QLatin1String(scheme.inactiveText), QLatin1String(scheme.highlight))
        .toUtf8();
}

// A menu bar of two menus of three items, and an area whose context menu
// opens where the right button presses.
QByteArray pointerAndKeyboardMenusQml() {
    return QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    id: window
    width: 600
    height: 400
    visible: true
    property alias area: area
    property alias contextMenu: contextMenu

    menuBar: MenuBar {
        objectName: "harnessMenuBar"
        Components.AppMenu {
            objectName: "harnessFileMenu"
            title: "&File"
            MenuItem { text: "&Open" }
            MenuItem { text: "&Save" }
            MenuItem { text: "&Quit" }
        }
        Components.AppMenu {
            objectName: "harnessEditMenu"
            title: "&Edit"
            MenuItem { text: "&Undo" }
            MenuItem { text: "&Redo" }
            MenuItem { text: "&Copy" }
        }
    }

    MouseArea {
        id: area
        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        onPressed: mouse => contextMenu.popupAt(area, mouse.x, mouse.y)
    }

    Components.AppMenu {
        id: contextMenu
        objectName: "harnessContextMenu"
        MenuItem { text: "&Play" }
        MenuItem { text: "&Queue" }
        MenuItem { text: "&Remove" }
    }
}
)QML");
}
// A window smaller than its menus: a File menu of twelve items with a
// submenu, a field that has the keyboard, and an area whose context menu
// opens where it is pressed.
// A standard key's action as the main window has it, its other bindings
// in the window, and a modal popup that repeats all of them, as a viewer
// does.
QByteArray standardKeyActionQml() {
    return QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    width: 240
    height: 160
    visible: true
    property alias action: action
    property alias popup: popup

    Components.ShortcutAction {
        id: action
        standardKey: StandardKey.Open
    }
    Components.WindowShortcuts {
        actions: [action]
    }
    Popup {
        id: popup
        modal: true
        width: 120
        height: 80
        Components.ActionShortcuts {
            actions: [action]
            active: popup.visible
        }
    }
}
)QML");
}

QByteArray smallWindowMenusQml() {
    return QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    id: window
    width: 260
    height: 140
    visible: true
    property alias field: field
    property alias area: area
    property alias contextMenu: contextMenu

    menuBar: MenuBar {
        Components.AppMenu {
            objectName: "smallFileMenu"
            title: "&File"
            Repeater {
                model: 11
                MenuItem { text: "Item number " + (index + 1) }
            }
            Components.AppMenu {
                objectName: "smallRecentMenu"
                title: "&Recent"
                MenuItem { text: "&One" }
                MenuItem { text: "&Two" }
            }
        }
    }

    TextField {
        id: field
        width: 120
        focus: true
    }

    Item {
        id: area
        anchors.fill: parent
        anchors.topMargin: 40
    }

    Components.AppMenu {
        id: contextMenu
        objectName: "smallContextMenu"
        MenuItem { text: "&Copy" }
        MenuItem { text: "&Paste" }
    }
}
)QML");
}

// The window a menu's items are in.
QQuickWindow *menuWindowOf(QObject *menu) {
    auto *content = qvariant_cast<QQuickItem *>(menu->property("contentItem"));
    return content != nullptr ? content->window() : nullptr;
}

// A window's place on the screen.
QRect globalRect(QWindow *window) {
    return QRect(window->mapToGlobal(QPoint(0, 0)), window->size());
}
// A menu's window shows at the size the menu ends at, its items whole in
// it. On Wayland the compositor keeps the size a menu window is first shown
// at when the menu has asked for another since, and menus showed as empty
// strips a few pixels high (#646).
void verifyMenuShownWhole(QObject *menu, QQuickWindow *window, const PopupShowSizes &sizes) {
    const QString name = menu->objectName().isEmpty()
        ? menu->property("title").toString() + QLatin1Char(' ') + qmlContext(menu)->baseUrl().fileName()
        : menu->objectName();
    QTRY_VERIFY2(menu->property("opened").toBool(), qPrintable(name));
    QQuickWindow *menuWindow = menuWindowOf(menu);
    QVERIFY2(menuWindow != nullptr && menuWindow != window, qPrintable(name));
    QTRY_VERIFY2(menuWindow->isExposed(), qPrintable(name));
    auto *list = qvariant_cast<QQuickItem *>(menu->property("contentItem"));
    QVERIFY2(list != nullptr, qPrintable(name));
    QTRY_VERIFY2(list->property("contentHeight").toReal() > 0, qPrintable(name));
    const QSize shown = sizes.lastShown(menuWindow);
    const QSize now = menuWindow->size();
    QVERIFY2(shown == now, qPrintable(QStringLiteral("%1: shown at %2x%3, then %4x%5")
                                          .arg(name).arg(shown.width()).arg(shown.height())
                                          .arg(now.width()).arg(now.height())));
    QCOMPARE(now, QSize(qCeil(menu->property("implicitWidth").toReal()),
                        qCeil(menu->property("implicitHeight").toReal())));
    // The items, as laid out open, fill the window, with no scroll bar.
    const qreal itemsHeight = list->property("contentHeight").toReal() + menu->property("topPadding").toReal()
        + menu->property("bottomPadding").toReal();
    QVERIFY2(std::abs(itemsHeight - now.height()) <= 1.0,
             qPrintable(QStringLiteral("%1: items %2 high in a window %3 high").arg(name).arg(itemsHeight).arg(now.height())));
    QVERIFY2(!list->property("interactive").toBool(), qPrintable(name));
}

// The shortcut events the application sends, and how many of them went to
// a key that had more than one owner, from its making to its end.
class ShortcutDeliveries : public QObject {
public:
    ShortcutDeliveries() { QCoreApplication::instance()->installEventFilter(this); }
    ~ShortcutDeliveries() override { QCoreApplication::instance()->removeEventFilter(this); }
    ShortcutDeliveries(const ShortcutDeliveries &) = delete;
    ShortcutDeliveries &operator=(const ShortcutDeliveries &) = delete;

    int sent{0};
    int ambiguous{0};

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Shortcut) {
            ++sent;
            ambiguous += static_cast<QShortcutEvent *>(event)->isAmbiguous() ? 1 : 0;
        }
        return QObject::eventFilter(watched, event);
    }
};

// An action whose shortcut the user changed before its items were made,
// shown by a button and by the items of a menu that is closed.
QByteArray changedShortcutActionQml() {
    return QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    id: window
    width: 240
    height: 160
    visible: true
    property alias action: action
    property alias menu: menu
    property var overrides: ({"stop": "Ctrl+Alt+P"})

    Components.ShortcutAction {
        id: action
        shortcutId: "stop"
        overrides: window.overrides
        text: "&Stop"
        defaultKeyBindings: ["Ctrl+Shift+Space"]
    }
    Components.WindowShortcuts {
        actions: [action]
    }
    Button {
        action: action
    }
    Components.AppMenu {
        id: menu
        Components.AppMenuItem { action: action }
        Components.AppMenuItem { action: action }
    }
}
)QML");
}

// Presses `key` `times` times in `window`; how many presses triggered
// `action`.
int pressesThatTrigger(QQuickWindow *window, QObject *action, const QKeySequence &key, int times) {
    QSignalSpy triggered(action, SIGNAL(triggered(QObject *)));
    for (int press = 0; press < times; ++press) {
        QTest::keySequence(window, key);
    }
    QCoreApplication::processEvents();
    return int(triggered.count());
}

// The text `label`, an item's shortcut, shows with `menu` open, where
// `key` must trigger the item's `action` once a press; the menu closed
// again, and `window` active, after.
QString shownKeyOpen(QQuickWindow *window, QObject *menu, QQuickItem *label, QObject *action, const QKeySequence &key) {
    QMetaObject::invokeMethod(menu, "open");
    if (!QTest::qWaitFor([menu] { return menu->property("opened").toBool(); })) {
        return QStringLiteral("(the menu did not open)");
    }
    const QString shown = label->isVisible() ? label->property("text").toString() : QString();
    // The menu's window has the keyboard.
    const int triggered = pressesThatTrigger(label->window(), action, key, 2);
    if (triggered != 2) {
        return QStringLiteral("(%1 of 2 presses triggered with the menu open)").arg(triggered);
    }
    QMetaObject::invokeMethod(menu, "close");
    window->requestActivate();
    if (!QTest::qWaitFor([menu, window] { return !menu->property("visible").toBool() && window->isActive(); })) {
        return QStringLiteral("(the menu did not close)");
    }
    window->contentItem()->forceActiveFocus();
    return shown;
}
} // namespace

// Takes the URLs Qt.openUrlExternally would open, so no browser starts.
class UrlRecorder : public QObject {
    Q_OBJECT

public:
    QList<QUrl> urls;

public slots:
    void open(const QUrl &url) { urls.push_back(url); }
};

class UiMenusTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void menuBarTitleReadsWhenOpenOrHovered_data();
    void menuBarTitleReadsWhenOpenOrHovered();
    void menuBarTellsHoverFromOpen_data();
    void menuBarTellsHoverFromOpen();
    void comboDescriptionReadsOnTheHighlight_data();
    void comboDescriptionReadsOnTheHighlight();
    void menuItemGlyphsGrowWithTheFont_data();
    void menuItemGlyphsGrowWithTheFont();
    void shortcutsKeepAGapFromTheWords_data();
    void shortcutsKeepAGapFromTheWords();
    void everyMenuItemIsAnAppMenuItem();
    void marksShareTheGlyphColumn_data();
    void marksShareTheGlyphColumn();
    void markedGlyphsKeepTwoColumns();
    void mirroredMenusReadFromTheRight();
    void queueMenuNamesHowManyRowsItRemoves();
    void queueMenuNamesHowManyRowsItMovesAndWhetherAnyCan();
    void queueMenuMarksItsRowsToPlayNextOrUnmarksThem();
    void showInLibraryShowsTheLibraryTree();
    void clearQueueShowsALineGlyph();
    void unmarkingShowsTheNoneGlyph();
    void playNextShowsTheAddNextGlyph();
    void menusReadInKdesWordsAndOrder();
    void libraryFolderMenuNamesTheFolder();
    void menusAnswerThePointerAndTheKeyboard();
    void viewMenuFollowsThePlot();
    void queueAndPlaybackItemsActOnTheBackend();
    void menusAreWindowsThatReachPastASmallWindow();
    void menusHighlightARowOnlyForThePointerOrTheKeyboard();
    void menuWindowsShowAtTheirFinalSize();
    void standardKeyActionTakesEveryBindingUnderAModalPopup();
    void changedShortcutHasOneOwnerInTheWindow();
    void shortcutChangedBeforeItsItemsHasOneOwner();
    void standardKeysReadAndWriteTheListsTheSettingsKeep();
    void openFolderNamesWhereItGoes();
    void playbackItemsAreOffWhereTheyCannotAct();
    void playbackItemsKeepTheirStateAsTheActionsChange();
    void everyMenuHeadingStartsItsGroup();
    void propertiesEndsEveryRowsCommandsAndAsksForItsItems();
    void globalMenuTakesTheMenusOnlyWhileThereIsOne();

private:
    // The checks that the tests above run in turn in one window; each says
    // what it checks where it is defined.
    void checkMenuBarHasTheSixKdeMenusInOrder(QQuickWindow *window);
    void checkMenusListTheirItemsInOrder(QQuickWindow *window);
    void checkWordingIsTitleCaseWithOneCharacterEllipsis(MainWindowFixture &main);
    void checkShortcutsAreTakenOnceEach(QQuickWindow *window);
    void checkCoverMenusGiveReplaceFromItunesAnIcon(QQuickWindow *window);
    void checkMenusHaveNoTransitionsOfTheirOwn(QQuickWindow *window);
    void checkHeadingsAreTextThatIsNotPicked(QQuickWindow *window);
    void checkMenuBarTitlesAreLitWithTheSelectionTint(QQuickWindow *window);
    void checkHeadingsAreSkippedByThePointerAndTheKeyboard(QQuickWindow *window);
    void checkPlayPauseItemNamesWhatItDoes(QQuickWindow *window);
    void checkFindOpensSearchOnCtrlF(QQuickWindow *window);
    void checkStandardKeysTriggerTheirActionsByEveryBinding(QQuickWindow *window);
    void checkSettingsAndHelpOpenTheirPages(QQuickWindow *window);
    void checkAboutKdeLinksTakeTheKeyboard(QQuickWindow *window);
    void checkVisualizationRadiosFollowThePlotSwitch(QQuickWindow *window);
    void checkScaleItemIsOffInWaveformMode(QQuickWindow *window);
    void checkLevelMeterIsPartOfThePlot(QQuickWindow *window);
    void checkRepeatRadiosFollowTheBackendAndSetIt(QQuickWindow *window);
    void checkEditMenuNamesItsUndoAndRedoAndClearsTheQueue(QQuickWindow *window);
    void checkQueueContextMenuShowsKeysItDoesNotTake(QQuickWindow *window);
    void checkLibraryContextMenuNamesWhatItActsOn(MainWindowFixture &main);
    void checkMenusAreWindowsOfTheirOwn(QQuickWindow *window);
    void checkContextMenuOpensAtThePointer(QQuickWindow *window);
    void checkShortcutsTriggerTheirActions(QQuickWindow *window);
    void checkGlobalMenuHasTheWindowsMenus(QQuickWindow *window);
};

void UiMenusTest::initTestCase() {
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
}

void UiMenusTest::init() {
    clearCapturedMessages();
}

void UiMenusTest::cleanup() {
    dropCapturedMessages(offscreenSizeHintsWarning());
    const QString messages = takeCapturedMessagesText();
    QVERIFY2(messages.isEmpty(), qPrintable(messages));
}

void UiMenusTest::cleanupTestCase() {
    stopCapturingMessages();
}

void UiMenusTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// What the menus say and hold, as declared: the window's menus are those
// KDE's apps have, in KDE's words, and take each shortcut once.
void UiMenusTest::menusReadInKdesWordsAndOrder() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkMenuBarHasTheSixKdeMenusInOrder(window); },
               [&] { checkMenusListTheirItemsInOrder(window); },
               [&] { checkWordingIsTitleCaseWithOneCharacterEllipsis(main); },
               [&] { checkShortcutsAreTakenOnceEach(window); },
               [&] { checkCoverMenusGiveReplaceFromItunesAnIcon(window); },
               [&] { checkMenusHaveNoTransitionsOfTheirOwn(window); },
               [&] { checkHeadingsAreTextThatIsNotPicked(window); },
               [&] { checkMenusAreWindowsOfTheirOwn(window); }});
}

// A library folder's menu names it, as the other rows' menus name theirs
// (it said "Play" and "Add to Queue").
void UiMenusTest::libraryFolderMenuNamesTheFolder() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    bridgeOf(window)->setProperty("libraryRootCount", 2);
    main.libraryModel.setExpandedKeys({kRootKey});
    main.libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree(true));
    QTRY_VERIFY(viewRow(window, "libraryView", 0) != nullptr);
    rightClick(window, viewRow(window, "libraryView", 0));
    QObject *menu = nullptr;
    QTRY_VERIFY((menu = visibleMenu(window, QStringLiteral("libraryContextMenu"))) != nullptr
                && menu->property("opened").toBool());
    QCOMPARE(rowsOf(menu).mid(0, 2),
             (QStringList{QStringLiteral("hint|Play Folder|Enter|media-playback-start"),
                          QStringLiteral("hint|Add Folder to Queue|Ctrl+Enter|media-playlist-append")}));
    QVERIFY(QMetaObject::invokeMethod(menu, "close"));
    QTRY_VERIFY(!menu->property("visible").toBool());
}

// The menus under the pointer and the keyboard, and the pages and dialogs
// their items open. Each check leaves the menus closed.
void UiMenusTest::menusAnswerThePointerAndTheKeyboard() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkMenuBarTitlesAreLitWithTheSelectionTint(window); },
               [&] { checkHeadingsAreSkippedByThePointerAndTheKeyboard(window); },
               [&] { checkPlayPauseItemNamesWhatItDoes(window); },
               [&] { checkFindOpensSearchOnCtrlF(window); },
               [&] { checkStandardKeysTriggerTheirActionsByEveryBinding(window); },
               [&] { checkSettingsAndHelpOpenTheirPages(window); },
               [&] { checkAboutKdeLinksTakeTheKeyboard(window); }});
}

// The View menu's items and the plot they show. Each check leaves the
// spectrogram shown, without its scale or the level meter.
void UiMenusTest::viewMenuFollowsThePlot() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkVisualizationRadiosFollowThePlotSwitch(window); },
               [&] { checkScaleItemIsOffInWaveformMode(window); },
               [&] { checkLevelMeterIsPartOfThePlot(window); }});
}

// The items that act on the queue and on playback, and the backend's state
// they follow. Each check sets the queue it needs.
void UiMenusTest::queueAndPlaybackItemsActOnTheBackend() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkRepeatRadiosFollowTheBackendAndSetIt(window); },
               [&] { checkEditMenuNamesItsUndoAndRedoAndClearsTheQueue(window); },
               [&] { checkQueueContextMenuShowsKeysItDoesNotTake(window); },
               [&] { checkContextMenuOpensAtThePointer(window); },
               [&] { checkLibraryContextMenuNamesWhatItActsOn(main); },
               [&] { checkShortcutsTriggerTheirActions(window); }});
}

// A menu is a window of its own, so a window smaller than the menu does not
// cut it off or squeeze it: it reaches past the window's bottom, its
// submenu opens beside it as another window, and a context menu opened near
// the window's corner reaches past its side, from the point it was opened
// at. The field has the keyboard again once a menu closes.
//
// Offscreen, Qt places the menus. On Wayland the compositor does, from the
// item each menu opens beside; it opens a menu window only for input it
// sent, which QTest's is not, so that was checked by hand under KWin.
void UiMenusTest::menusAreWindowsThatReachPastASmallWindow() {
    movePointerOffTheWindows();
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(smallWindowMenusQml(),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/SmallWindowMenus.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *field = qvariant_cast<QQuickItem *>(root->property("field"));
    auto *area = qvariant_cast<QQuickItem *>(root->property("area"));
    QObject *contextMenu = qvariant_cast<QObject *>(root->property("contextMenu"));
    QObject *fileMenu = root->findChild<QObject *>(QStringLiteral("smallFileMenu"));
    QObject *recentMenu = root->findChild<QObject *>(QStringLiteral("smallRecentMenu"));
    QVERIFY(field != nullptr && area != nullptr && contextMenu != nullptr && fileMenu != nullptr
            && recentMenu != nullptr);
    QTRY_VERIFY(field->hasActiveFocus());
    const QRect windowRect = globalRect(window);

    // The menu bar's menu: a window over the main one, from the title down,
    // the whole of its items past the window's bottom.
    QQuickItem *file = menuBarItemAt(qvariant_cast<QObject *>(root->property("menuBar")), 0);
    QVERIFY(file != nullptr);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(file).center().toPoint());
    QTRY_VERIFY(fileMenu->property("opened").toBool());
    QQuickWindow *fileWindow = menuWindowOf(fileMenu);
    QVERIFY(fileWindow != nullptr && fileWindow != window);
    QCOMPARE(fileWindow->type(), Qt::Popup);
    QCOMPARE(fileWindow->transientParent(), window);
    QTRY_VERIFY(fileWindow->isExposed());
    const QPoint fileAt = window->mapToGlobal(sceneRect(file).bottomLeft().toPoint());
    QTRY_VERIFY2(std::abs(globalRect(fileWindow).left() - fileAt.x()) <= 2
                     && std::abs(globalRect(fileWindow).top() - fileAt.y()) <= 2,
                 qPrintable(QStringLiteral("menu at %1,%2, title's corner at %3,%4")
                                .arg(globalRect(fileWindow).left()).arg(globalRect(fileWindow).top())
                                .arg(fileAt.x()).arg(fileAt.y())));
    QVERIFY2(globalRect(fileWindow).bottom() > windowRect.bottom() + 100,
             qPrintable(QStringLiteral("menu's bottom %1, window's %2")
                            .arg(globalRect(fileWindow).bottom()).arg(windowRect.bottom())));
    QVERIFY(fileWindow->height() >= qCeil(fileMenu->property("implicitHeight").toReal()));

    // Its submenu: another window, beside it, from the keyboard.
    QQuickItem *recent = menuItems(fileMenu).value(11);
    QVERIFY(recent != nullptr);
    fileMenu->setProperty("currentIndex", 11);
    QTRY_VERIFY(recent->hasActiveFocus());
    QTest::keyClick(fileWindow, Qt::Key_Right);
    QTRY_VERIFY(recentMenu->property("opened").toBool());
    QQuickWindow *recentWindow = menuWindowOf(recentMenu);
    QVERIFY(recentWindow != nullptr && recentWindow != fileWindow && recentWindow != window);
    QTRY_VERIFY(recentWindow->isExposed());
    QTRY_VERIFY2(globalRect(recentWindow).left() >= globalRect(fileWindow).right() - 8,
                 qPrintable(QStringLiteral("submenu's left %1, menu's right %2")
                                .arg(globalRect(recentWindow).left()).arg(globalRect(fileWindow).right())));
    QTest::keyClick(recentWindow, Qt::Key_Escape);
    QTRY_VERIFY(!recentMenu->property("visible").toBool());
    QTRY_VERIFY(fileMenu->property("opened").toBool());
    QTest::keyClick(fileWindow, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());
    QTRY_VERIFY(field->hasActiveFocus());

    // A context menu near the window's corner: at the point, past the
    // window's side. Its parent is an item a pixel in size at the point,
    // hidden, in the item it opened for, which the compositor opens it
    // beside.
    const QPointF point(area->width() - 12, area->height() - 12);
    QVERIFY(QMetaObject::invokeMethod(contextMenu, "popupAt", Q_ARG(QVariant, QVariant::fromValue(area)),
                                      Q_ARG(QVariant, point.x()), Q_ARG(QVariant, point.y())));
    QTRY_VERIFY(contextMenu->property("opened").toBool());
    auto *anchor = qvariant_cast<QQuickItem *>(contextMenu->property("parent"));
    QVERIFY(anchor != nullptr);
    QCOMPARE(anchor->objectName(), QStringLiteral("appMenuPointAnchor"));
    QCOMPARE(anchor->parentItem(), area);
    QCOMPARE(QPointF(anchor->x(), anchor->y()), point);
    QCOMPARE(QSizeF(anchor->width(), anchor->height()), QSizeF(1, 1));
    QVERIFY(!anchor->isVisible());
    QQuickWindow *contextWindow = menuWindowOf(contextMenu);
    QVERIFY(contextWindow != nullptr && contextWindow != window);
    QTRY_VERIFY(contextWindow->isExposed());
    const QPoint pointAt = window->mapToGlobal(area->mapToScene(point).toPoint());
    QTRY_VERIFY2(std::abs(globalRect(contextWindow).left() - pointAt.x()) <= 2
                     && std::abs(globalRect(contextWindow).top() - pointAt.y()) <= 2,
                 qPrintable(QStringLiteral("menu at %1,%2, point at %3,%4")
                                .arg(globalRect(contextWindow).left()).arg(globalRect(contextWindow).top())
                                .arg(pointAt.x()).arg(pointAt.y())));
    QVERIFY(globalRect(contextWindow).right() > windowRect.right());
    QVERIFY(globalRect(contextWindow).bottom() > windowRect.bottom());
    QTest::keyClick(contextWindow, Qt::Key_Escape);
    QTRY_VERIFY(!contextMenu->property("visible").toBool());
    QTRY_VERIFY(field->hasActiveFocus());
}

namespace {
// The rows of `menu` that are highlighted, by index.
QList<int> highlightedRows(QObject *menu) {
    QList<int> rows;
    const QList<QQuickItem *> items = menuItems(menu);
    for (int i = 0; i < items.size(); ++i) {
        if (items.at(i)->property("highlighted").toBool()) {
            rows << i;
        }
    }
    return rows;
}

// Waits for `window` to draw two more frames: the hover of what is under
// the pointer is delivered as a frame is drawn. The render loop may swap
// frames on a thread of its own, so they are counted on this one.
bool waitForFrames(QQuickWindow *window) {
    QObject receiver;
    int frames = 0;
    QObject::connect(window, &QQuickWindow::frameSwapped, &receiver, [&frames]() { ++frames; },
                     Qt::QueuedConnection);
    window->update();
    return QTest::qWaitFor([&]() {
        if (frames < 2) {
            window->update();
        }
        return frames >= 2;
    });
}
} // namespace

// A menu opened with the pointer highlights no row until the pointer is on
// one, and the first arrow key highlights the first row; a menu of the
// menu bar opened from the keyboard highlights its first row at once, as
// KDE's menus do (#900). The menu bar's menus and a context menu alike.
//
// Offscreen, Qt places the menus' windows itself, before they show. On
// Wayland the compositor does, and the pointer that opened a menu was
// taken as over its rows; that is checked under KWin, with real input
// (tst_menu_windows.cpp).
void UiMenusTest::menusHighlightARowOnlyForThePointerOrTheKeyboard() {
    movePointerOffTheWindows();
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(pointerAndKeyboardMenusQml(),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/PointerAndKeyboardMenus.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    QObject *menuBar = qvariant_cast<QObject *>(root->property("menuBar"));
    QObject *fileMenu = root->findChild<QObject *>(QStringLiteral("harnessFileMenu"));
    QObject *contextMenu = qvariant_cast<QObject *>(root->property("contextMenu"));
    QQuickItem *file = menuBarItemAt(menuBar, 0);
    QVERIFY(menuBar != nullptr && fileMenu != nullptr && contextMenu != nullptr && file != nullptr);

    // Opened with the pointer, the pointer still on the title or the point
    // it opened at: no row, until the pointer is on one. Opened again, the
    // first arrow key: the first row.
    const auto openedByThePointer = [&](QObject *menu, const std::function<void()> &open) {
        open();
        QTRY_VERIFY(menu->property("opened").toBool());
        QQuickWindow *menuWindow = menuWindowOf(menu);
        QVERIFY(menuWindow != nullptr && menuWindow != window);
        QTRY_VERIFY(QGuiApplication::focusWindow() == menuWindow);
        QVERIFY(waitForFrames(menuWindow));
        QCOMPARE(menu->property("currentIndex").toInt(), -1);
        QCOMPARE(highlightedRows(menu), QList<int>());

        QQuickItem *second = menuItems(menu).value(1);
        QVERIFY(second != nullptr);
        QTest::mouseMove(menuWindow, sceneRect(second).center().toPoint());
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 1);
        QCOMPARE(highlightedRows(menu), QList<int>{1});
        QTest::keyClick(menuWindow, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(window->isActive());

        open();
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(QGuiApplication::focusWindow() == menuWindow);
        QVERIFY(waitForFrames(menuWindow));
        QCOMPARE(highlightedRows(menu), QList<int>());
        QTest::keyClick(menuWindow, Qt::Key_Down);
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 0);
        QCOMPARE(highlightedRows(menu), QList<int>{0});
        QTest::keyClick(menuWindow, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(window->isActive());
    };
    openedByThePointer(fileMenu, [&]() {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(file).center().toPoint());
    });
    if (QTest::currentTestFailed()) {
        return;
    }
    openedByThePointer(contextMenu, [&]() {
        QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
    });
    if (QTest::currentTestFailed()) {
        return;
    }

    // From the keyboard, on the menu bar: Down opens the title's menu at
    // its first row.
    QMetaObject::invokeMethod(menuBar, "forceActiveFocus");
    QTRY_VERIFY(menuBar->property("activeFocus").toBool());
    if (!file->property("highlighted").toBool()) {
        QTest::keyClick(window, Qt::Key_Right);
    }
    QTRY_VERIFY(file->property("highlighted").toBool());
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(fileMenu->property("opened").toBool());
    QQuickWindow *fileWindow = menuWindowOf(fileMenu);
    QTRY_VERIFY(QGuiApplication::focusWindow() == fileWindow);
    QVERIFY(waitForFrames(fileWindow));
    QCOMPARE(fileMenu->property("currentIndex").toInt(), 0);
    QCOMPARE(highlightedRows(fileMenu), QList<int>{0});
    QTest::keyClick(fileWindow, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());
}

// Each menu's window shows at the size the menu ends at, its items whole in
// it, the first time it opens and every time after: a context menu first
// opened in a fresh window, the menu bar's menus as the pointer moves from
// title to title with one open, and every other menu of the window (#646).
// Closed, Breeze's menu items are 0 high, and the menu was a strip a few
// pixels high; Qt shows a menu's window at its closed size.
void UiMenusTest::menuWindowsShowAtTheirFinalSize() {
    PopupShowSizes sizes;
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");

    // The queue's context menu, the window's first menu.
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QQuickItem *row = nullptr;
    QTRY_VERIFY((row = viewRow(window, "playlistView", 1)) != nullptr);
    QObject *queueMenu = window->findChild<QObject *>(QStringLiteral("playlistContextMenu"));
    QVERIFY(queueMenu != nullptr);
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier,
                      (sceneRect(row).topLeft() + QPointF(60, row->height() / 2)).toPoint());
    verifyMenuShownWhole(queueMenu, window, sizes);
    if (QTest::currentTestFailed()) {
        return;
    }
    QTest::keyClick(menuWindowOf(queueMenu), Qt::Key_Escape);
    QTRY_VERIFY(!queueMenu->property("visible").toBool());

    // The menu bar: File opened with a click, then each title hovered in
    // turn, which opens its menu in place of the last, and back to File.
    const QList<QObject *> menus = menusOf(window);
    QVERIFY(menus.size() >= 2);
    QObject *menuBar = menuBarOf(window);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(menuBarItemAt(menuBar, 0)).center().toPoint());
    verifyMenuShownWhole(menus.first(), window, sizes);
    if (QTest::currentTestFailed()) {
        return;
    }
    QList<int> order;
    for (int i = 1; i < menus.size(); ++i) {
        order << i;
    }
    order << 0;
    int last = 0;
    for (int index : order) {
        QTest::mouseMove(window, sceneRect(menuBarItemAt(menuBar, index)).center().toPoint());
        verifyMenuShownWhole(menus.at(index), window, sizes);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY(!menus.at(last)->property("visible").toBool());
        last = index;
    }
    QTest::keyClick(menuWindowOf(menus.first()), Qt::Key_Escape);
    QTRY_VERIFY(!menus.first()->property("visible").toBool());

    // Every other menu of the window that is a window of its own, opened
    // over the item it opens beside.
    const QString ours = QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/")).toString();
    constexpr int windowPopup = 1;
    int opened = 0;
    for (QObject *menu : window->findChildren<QObject *>()) {
        const QQmlContext *context = qmlContext(menu);
        if (!menu->inherits("QQuickMenu") || context == nullptr || !context->baseUrl().toString().startsWith(ours)
            || menu->property("popupType").toInt() != windowPopup || menus.contains(menu) || menu == queueMenu) {
            continue;
        }
        auto *parent = qvariant_cast<QQuickItem *>(menu->property("parent"));
        // Those of dialogs, which are closed, are left out.
        if (parent == nullptr || !parent->isVisible() || parent->window() != window) {
            continue;
        }
        QMetaObject::invokeMethod(menu, "open");
        verifyMenuShownWhole(menu, window, sizes);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTest::keyClick(menuWindowOf(menu), Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        ++opened;
    }
    QVERIFY(opened > 0);
    // Opening them warned of nothing, in the style the app sets: Breeze's
    // menu item, shown an action's standard key, took only its first binding
    // and warned of the rest, as of Open's Open key (#581).
    QCOMPARE(QQuickStyle::name(), QStringLiteral("org.kde.desktop"));
    const QStringList shortcutWarnings = capturedMessagesContaining(QStringLiteral("Shortcut:"));
    QVERIFY2(shortcutWarnings.isEmpty(), qPrintable(shortcutWarnings.join(QLatin1Char('\n'))));
}

// A viewer's modal popup blocks the window's shortcuts and repeats them, a
// standard key's with every binding, as the window has them (#581). On
// Plasma, Quit has more than one; offscreen, Open does.
void UiMenusTest::standardKeyActionTakesEveryBindingUnderAModalPopup() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(standardKeyActionQml(),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/ShortcutAction.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    QObject *action = qvariant_cast<QObject *>(root->property("action"));
    QObject *popup = qvariant_cast<QObject *>(root->property("popup"));
    QVERIFY(action != nullptr && popup != nullptr);
    const QList<QKeySequence> bindings = QKeySequence::keyBindings(QKeySequence::Open);
    QVERIFY(bindings.size() > 1);

    QSignalSpy triggered(action, SIGNAL(triggered(QObject *)));
    for (const bool underPopup : {false, true}) {
        if (underPopup) {
            QMetaObject::invokeMethod(popup, "open");
            QTRY_VERIFY(popup->property("opened").toBool());
        }
        for (const QKeySequence &binding : bindings) {
            const int before = triggered.count();
            QTest::keySequence(window, binding);
            // Once: a key two shortcuts shared would trigger neither.
            QTRY_VERIFY2(triggered.count() == before + 1,
                         qPrintable(binding.toString() + (underPopup ? QStringLiteral(" under the popup") : QString())));
        }
    }
    QCOMPARE(triggered.count(), 2 * bindings.size());
    // QTest's, as it gives the Open key no text.
    dropCapturedMessagesMatching(QRegularExpression(QStringLiteral("^keyToAscii Unhandled key code Qt::Key_\\w+$")));
}

// A shortcut the user changed belongs to its action alone, as the default
// did: each press of the new key triggers it once, the old key nothing,
// and the action's menu item shows the new key. Qt's Action, given a new
// shortcut, took the key again for every item that shows the action, the
// transport's button and the hidden menu items too, so the key had three
// owners and each press went to the next (#870). The app's saved
// shortcuts reach the window this way too, from the backend's first
// snapshot after the window is made.
void UiMenusTest::changedShortcutHasOneOwnerInTheWindow() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    auto *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    QObject *stop = child(window, "stopAction");
    QObject *playback = menuNamed(window, "playbackMenu");
    QVERIFY(bridge != nullptr && stop != nullptr && playback != nullptr);
    QQuickItem *stopItem = nullptr;
    for (QQuickItem *item : menuItems(playback)) {
        if (qvariant_cast<QObject *>(item->property("action")) == stop) {
            stopItem = item;
        }
    }
    QVERIFY(stopItem != nullptr);
    QQuickItem *shownKey = childNamed(stopItem, "appMenuItemShortcut");
    QVERIFY(shownKey != nullptr);
    const QKeySequence defaultKey(QStringLiteral("Ctrl+Shift+Space"));
    // Keys without Alt, which alone would close the open menu.
    const QKeySequence changedKey(QStringLiteral("Ctrl+Shift+F7"));
    window->contentItem()->forceActiveFocus();

    ShortcutDeliveries deliveries;
    QCOMPARE(pressesThatTrigger(window, stop, defaultKey, 3), 3);
    QCOMPARE(deliveries.sent, 3);
    QCOMPARE(deliveries.ambiguous, 0);

    bridge->setProperty("keyboardShortcuts", QVariantMap{{QStringLiteral("stop"), changedKey.toString()}});
    QCOMPARE(pressesThatTrigger(window, stop, changedKey, 4), 4);
    QCOMPARE(pressesThatTrigger(window, stop, defaultKey, 2), 0);
    QCOMPARE(deliveries.sent, 7);
    QCOMPARE(deliveries.ambiguous, 0);

    // The menu shows the new key, which its item takes while it is open,
    // as a widget menu's does; and once the menu has hidden the item
    // again, the window has the key back, still with one owner.
    QCOMPARE(shownKeyOpen(window, playback, shownKey, stop, changedKey), changedKey.toString(QKeySequence::NativeText));
    QCOMPARE(pressesThatTrigger(window, stop, changedKey, 3), 3);
    QCOMPARE(deliveries.sent, 12);
    QCOMPARE(deliveries.ambiguous, 0);

    // An alternate is the window's alone: the open menu's item takes only
    // the key it shows, as Qt's do, and leaves the rest, which could be a
    // mnemonic's letter, to the menu.
    const QKeySequence alternate(QStringLiteral("Ctrl+Shift+F8"));
    bridge->setProperty("keyboardShortcuts", QVariantMap{
        {QStringLiteral("stop"), changedKey.toString() + QStringLiteral("; ") + alternate.toString()}});
    QCOMPARE(pressesThatTrigger(window, stop, alternate, 2), 2);
    QMetaObject::invokeMethod(playback, "open");
    QTRY_VERIFY(playback->property("opened").toBool());
    QCOMPARE(pressesThatTrigger(shownKey->window(), stop, alternate, 2), 0);
    QCOMPARE(pressesThatTrigger(shownKey->window(), stop, changedKey, 2), 2);
    QMetaObject::invokeMethod(playback, "close");
    QTRY_VERIFY(!playback->property("visible").toBool());
    window->requestActivate();
    QTRY_VERIFY(window->isActive());
    window->contentItem()->forceActiveFocus();
    QCOMPARE(deliveries.ambiguous, 0);

    // Back to the default, which has one owner again.
    bridge->setProperty("keyboardShortcuts", QVariantMap{});
    QCOMPARE(pressesThatTrigger(window, stop, defaultKey, 3), 3);
    QCOMPARE(pressesThatTrigger(window, stop, changedKey, 2), 0);
    QCOMPARE(shownKeyOpen(window, playback, shownKey, stop, defaultKey), defaultKey.toString(QKeySequence::NativeText));
    QCOMPARE(pressesThatTrigger(window, stop, defaultKey, 3), 3);
    QCOMPARE(deliveries.ambiguous, 0);
}

// The same with the user's shortcut in place before the action's button
// and menu items are made, and changed while they are.
void UiMenusTest::shortcutChangedBeforeItsItemsHasOneOwner() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(changedShortcutActionQml(),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/ShortcutAction.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    QObject *action = qvariant_cast<QObject *>(root->property("action"));
    QObject *menu = qvariant_cast<QObject *>(root->property("menu"));
    QVERIFY(action != nullptr && menu != nullptr);
    QQuickItem *shownKey = childNamed(menuItems(menu).constFirst(), "appMenuItemShortcut");
    QVERIFY(shownKey != nullptr);
    const QKeySequence saved(QStringLiteral("Ctrl+Alt+P"));
    const QKeySequence changed(QStringLiteral("Ctrl+Alt+J"));

    ShortcutDeliveries deliveries;
    QCOMPARE(pressesThatTrigger(window, action, saved, 3), 3);
    QCOMPARE(pressesThatTrigger(window, action, QKeySequence(QStringLiteral("Ctrl+Shift+Space")), 2), 0);
    QCOMPARE(shownKeyOpen(window, menu, shownKey, action, saved), saved.toString(QKeySequence::NativeText));

    root->setProperty("overrides", QVariantMap{{QStringLiteral("stop"), changed.toString()}});
    QCOMPARE(pressesThatTrigger(window, action, changed, 3), 3);
    QCOMPARE(pressesThatTrigger(window, action, saved, 2), 0);
    QCOMPARE(shownKeyOpen(window, menu, shownKey, action, changed), changed.toString(QKeySequence::NativeText));
    QCOMPARE(pressesThatTrigger(window, action, changed, 3), 3);
    QCOMPARE(deliveries.sent, 13);
    QCOMPARE(deliveries.ambiguous, 0);
}

// Each of the window's menus is a window of its own but the album art
// viewer's, which moves between the viewer's full-screen window and the
// main window (see AlbumArtSurface.qml).
void UiMenusTest::checkMenusAreWindowsOfTheirOwn(QQuickWindow *window) {
    constexpr int itemPopup = 0;
    constexpr int windowPopup = 1;
    QStringList found;
    const QString ours = QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/")).toString();
    for (QObject *menu : window->findChildren<QObject *>()) {
        const QQmlContext *context = qmlContext(menu);
        // Kirigami's own, such as a link's Copy Link, are left as they are.
        if (!menu->inherits("QQuickMenu") || context == nullptr || !context->baseUrl().toString().startsWith(ours)) {
            continue;
        }
        const bool viewer = menu->objectName() == QLatin1String("albumArtViewerContextMenu");
        // A window menu has no fade out (see AppMenu.qml); the viewer's,
        // an item, keeps the style's.
        QVERIFY2((qvariant_cast<QObject *>(menu->property("exit")) == nullptr) != viewer,
                 qPrintable(menu->objectName()));
        QVERIFY2(menu->property("popupType").toInt() == (viewer ? itemPopup : windowPopup),
                 qPrintable(QString::fromLatin1(menu->metaObject()->className()) + QLatin1Char(' ')
                            + menu->objectName() + QLatin1Char(' ')
                            + context->baseUrl().fileName()));
        found << menu->objectName();
    }
    for (const char *name : {"fileMenu", "playbackMenu", "playlistContextMenu", "libraryContextMenu",
                             "albumArtMenu", "scrobbleIndicatorMenu", "albumArtViewerContextMenu"}) {
        QVERIFY2(found.contains(QLatin1String(name)), name);
    }

    // Each of the menu bar's menus opens as one, over the main window, and
    // its window goes as it closes: on Wayland a menu opened while another
    // menu's window still shows is made its child, and goes with it.
    for (QObject *menu : menusOf(window)) {
        QMetaObject::invokeMethod(menu, "open");
        QTRY_VERIFY(menu->property("opened").toBool());
        QQuickWindow *menuWindow = menuWindowOf(menu);
        QVERIFY2(menuWindow != nullptr && menuWindow != window, qPrintable(menu->objectName()));
        QCOMPARE(menuWindow->type(), Qt::Popup);
        QCOMPARE(menuWindow->transientParent(), window);
        QTRY_VERIFY(menuWindow->isVisible());
        QTest::keyClick(menuWindow, Qt::Key_Escape);
        QVERIFY2(!menuWindow->isVisible(), qPrintable(menu->objectName()));
        QVERIFY(!menu->property("visible").toBool());
    }
}

// The queue's context menu opens where the right button pressed, on the
// row, not at the row's or the list's corner.
void UiMenusTest::checkContextMenuOpensAtThePointer(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QQuickItem *row = nullptr;
    QTRY_VERIFY((row = viewRow(window, "playlistView", 1)) != nullptr);
    // Its items are as wide closed as open: the menu's window takes the
    // closed menu's size when it is made (see KeyHintMenuItem.qml).
    QObject *menu = window->findChild<QObject *>(QStringLiteral("playlistContextMenu"));
    QVERIFY(menu != nullptr && !menu->property("visible").toBool());
    QList<qreal> closedWidths;
    for (QQuickItem *item : menuItems(menu)) {
        closedWidths << item->implicitWidth();
    }
    const QPoint at = (sceneRect(row).topLeft() + QPointF(60, row->height() / 2)).toPoint();
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, at);
    QTRY_VERIFY(menu->property("opened").toBool());
    QList<qreal> openWidths;
    for (QQuickItem *item : menuItems(menu)) {
        openWidths << item->implicitWidth();
    }
    QCOMPARE(openWidths, closedWidths);
    auto *anchor = qvariant_cast<QQuickItem *>(menu->property("parent"));
    QVERIFY(anchor != nullptr);
    QCOMPARE(anchor->objectName(), QStringLiteral("appMenuPointAnchor"));
    QCOMPARE(anchor->mapToScene(QPointF(0, 0)).toPoint(), at);
    QVERIFY(row->isAncestorOf(anchor));
    QQuickWindow *menuWindow = menuWindowOf(menu);
    QVERIFY(menuWindow != nullptr && menuWindow != window);
    const QPoint pointAt = window->mapToGlobal(at);
    QTRY_VERIFY2(std::abs(globalRect(menuWindow).left() - pointAt.x()) <= 2
                     && std::abs(globalRect(menuWindow).top() - pointAt.y()) <= 2,
                 qPrintable(QStringLiteral("menu at %1,%2, pressed at %3,%4")
                                .arg(globalRect(menuWindow).left()).arg(globalRect(menuWindow).top())
                                .arg(pointAt.x()).arg(pointAt.y())));
    QTest::keyClick(menuWindow, Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());
}

void UiMenusTest::checkMenuBarHasTheSixKdeMenusInOrder(QQuickWindow *window) {

    QStringList titles;
    for (QObject *menu : menusOf(window)) {
        titles << menu->property("title").toString();
    }
    QCOMPARE(titles, (QStringList{QStringLiteral("&File"), QStringLiteral("&Edit"), QStringLiteral("&View"),
                                  QStringLiteral("&Playback"), QStringLiteral("&Settings"),
                                  QStringLiteral("&Help")}));
}

// Main.qml's titles are the app's: plain, they show the bar; open, the
// selection tint of the lists, with the text colour on both.
void UiMenusTest::checkMenuBarTitlesAreLitWithTheSelectionTint(QQuickWindow *window) {
    auto *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
    QObject *menuBar = menuBarOf(window);
    QVERIFY(palette != nullptr && menuBar != nullptr);
    const QColor text = palette->property("text").value<QColor>();
    const QColor selection = palette->property("selection").value<QColor>();

    // Fresh, with the pointer off the window, no title is lit.
    QVERIFY(!window->geometry().contains(QCursor::pos()));
    const QList<QObject *> menus = menusOf(window);
    QCOMPARE(menuBar->property("count").toInt(), menus.size());
    for (int i = 0; i < menus.size(); ++i) {
        QQuickItem *title = menuBarItemAt(menuBar, i);
        QVERIFY(title != nullptr);
        const QString name = withoutMnemonic(menus.at(i)->property("title").toString());
        QQuickItem *label = childNamed(title, "menuBarItemLabel");
        QQuickItem *background = childNamed(title, "menuBarItemBackground");
        QVERIFY2(label != nullptr && background != nullptr, qPrintable(name));
        QCOMPARE(label->property("color").value<QColor>(), text);
        QVERIFY2(!background->isVisible(), qPrintable(name));
    }

    // Opened, View is lit; closed, it is plain again. Escape can leave the
    // keyboard on the bar, with View the current title and lit; a second
    // Escape leaves the bar.
    QQuickItem *view = menuBarItemAt(menuBar, 2);
    QQuickItem *viewBackground = childNamed(view, "menuBarItemBackground");
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(view).center().toPoint());
    QTRY_VERIFY(menus.at(2)->property("visible").toBool());
    QTRY_COMPARE(viewBackground->opacity(), 1.0);
    QCOMPARE(viewBackground->property("color").value<QColor>(), selection);
    QTest::mouseMove(window, QPoint(window->width() / 2, window->height() / 2));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!menus.at(2)->property("visible").toBool());
    if (view->property("highlighted").toBool()) {
        QTRY_COMPARE(viewBackground->opacity(), 1.0);
        QTest::keyClick(window, Qt::Key_Escape);
    }
    QTRY_VERIFY(!view->property("highlighted").toBool());
    QTRY_VERIFY(!viewBackground->isVisible());
}

void UiMenusTest::menuBarTitleReadsWhenOpenOrHovered_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
}

// The open title is the text colour on the selection tint, as in the
// lists, and well over 4.5:1 in both themes (the style's white on
// a translucent accent was 2.08:1 in light). It keeps the style's
// size, padding and Alt mnemonics, and Alt+letter opens its menu.
void UiMenusTest::menuBarTitleReadsWhenOpenOrHovered() {
    QFETCH(bool, dark);
    const Scheme &scheme = dark ? kBreezeDark : kBreezeLight;
    movePointerOffTheWindows();
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(menuBarHarnessQml(scheme),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/MenuBarHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *tokens = qvariant_cast<QObject *>(root->property("tokens"));
    QObject *menuBar = qvariant_cast<QObject *>(root->property("menuBar"));
    QVERIFY(tokens != nullptr && menuBar != nullptr);
    QObject *fileMenu = root->findChild<QObject *>(QStringLiteral("harnessFileMenu"));
    QQuickItem *file = menuBarItemAt(menuBar, 0);
    QQuickItem *edit = menuBarItemAt(menuBar, 1);
    QVERIFY(fileMenu != nullptr && file != nullptr && edit != nullptr);
    QQuickItem *label = childNamed(file, "menuBarItemLabel");
    QQuickItem *background = childNamed(file, "menuBarItemBackground");
    QVERIFY(label != nullptr && background != nullptr);

    // The declared colours: the text on the selection tint.
    const QColor text = tokens->property("text").value<QColor>();
    const QColor selection = tokens->property("selection").value<QColor>();
    QCOMPARE(text, QColor(QLatin1String(scheme.text)));
    QCOMPARE(selection.alpha(), 255);
    const double ratio = contrastRatio(text, selection);
    QVERIFY2(ratio >= 4.5, qPrintable(QStringLiteral("%1 on %2 is %3:1")
                                          .arg(text.name(), selection.name()).arg(ratio, 0, 'f', 2)));
    QVERIFY2(ratio >= (dark ? 9.5 : 10.0), qPrintable(QString::number(ratio)));

    // The style's size and padding.
    QCOMPARE(file->property("leftPadding").toReal(), file->property("rightPadding").toReal());
    QVERIFY(file->property("leftPadding").toReal() > 0.0);
    QCOMPARE(file->property("topPadding").toReal(), file->property("bottomPadding").toReal());
    QVERIFY(file->property("topPadding").toReal() > 0.0);
    QCOMPARE(file->width(), std::max(file->property("implicitBackgroundWidth").toReal(),
                                     file->property("implicitContentWidth").toReal()
                                         + file->property("leftPadding").toReal()
                                         + file->property("rightPadding").toReal()));

    // Plain, with the pointer off the window: the bar shows through, and
    // the text is the text colour.
    QVERIFY(!window->geometry().contains(QCursor::pos()));
    QVERIFY(!background->isVisible());
    QCOMPARE(label->property("color").value<QColor>(), text);

    // Hovered: lit with the chrome's hover tint (see
    // menuBarTellsHoverFromOpen).
    QTest::mouseMove(window, sceneRect(file).center().toPoint());
    QTRY_COMPARE(background->opacity(), 1.0);
    QCOMPARE(label->property("color").value<QColor>(), text);
    QVERIFY(!childNamed(edit, "menuBarItemBackground")->isVisible());

    // Open: lit, and drawn so.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(file).center().toPoint());
    QTRY_VERIFY(fileMenu->property("visible").toBool());
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 10));
    QTRY_COMPARE(background->opacity(), 1.0);
    QCOMPARE(label->property("color").value<QColor>(), text);
    const QImage image = window->grabWindow();
    const qreal scale = static_cast<qreal>(image.width()) / window->width();
    const QPointF corner = sceneRect(file).topLeft() + QPointF(2, 2);
    const QColor drawn = image.pixelColor(static_cast<int>(corner.x() * scale), static_cast<int>(corner.y() * scale));
    QVERIFY2(channelDistance(drawn, selection) <= 1,
             qPrintable(QStringLiteral("drawn %1, selection %2").arg(drawn.name(), selection.name())));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());
    QTRY_VERIFY(!background->isVisible());

    // Alt underlines the mnemonics, and Alt+F opens File.
    QVERIFY(!label->property("text").toString().contains(QStringLiteral("<u>")));
    QTest::keyPress(window, Qt::Key_Alt, Qt::AltModifier);
    QTRY_VERIFY2(label->property("text").toString().contains(QStringLiteral("<u>F</u>")),
                 qPrintable(label->property("text").toString()));
    QTest::keyClick(window, Qt::Key_F, Qt::AltModifier);
    QTest::keyRelease(window, Qt::Key_Alt, Qt::NoModifier);
    QTRY_VERIFY(fileMenu->property("visible").toBool());
    QTRY_COMPARE(background->opacity(), 1.0);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());
}

void UiMenusTest::menuBarTellsHoverFromOpen_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
}

// A title the pointer only passes over, with no menu open, takes the
// chrome's neutral hover tint; an open title, or the current one the
// keyboard is on, the selection tint. The two read apart as drawn, and
// the hover still stands out from the bar.
void UiMenusTest::menuBarTellsHoverFromOpen() {
    QFETCH(bool, dark);
    const Scheme &scheme = dark ? kBreezeDark : kBreezeLight;
    movePointerOffTheWindows();
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(menuBarHarnessQml(scheme),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/MenuBarHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *tokens = qvariant_cast<QObject *>(root->property("tokens"));
    QObject *menuBar = qvariant_cast<QObject *>(root->property("menuBar"));
    QVERIFY(tokens != nullptr && menuBar != nullptr);
    QObject *fileMenu = root->findChild<QObject *>(QStringLiteral("harnessFileMenu"));
    QQuickItem *file = menuBarItemAt(menuBar, 0);
    QVERIFY(fileMenu != nullptr && file != nullptr);
    QQuickItem *background = childNamed(file, "menuBarItemBackground");
    QVERIFY(background != nullptr);

    const QColor selection = tokens->property("selection").value<QColor>();
    const QColor chrome = tokens->property("chrome").value<QColor>();
    QVariant hoverTint;
    QVERIFY(QMetaObject::invokeMethod(tokens, "hoverOn", Q_RETURN_ARG(QVariant, hoverTint), Q_ARG(QVariant, chrome)));
    const QColor hover = hoverTint.value<QColor>();
    QVERIFY(hover.isValid() && hover.alpha() < 255);

    // A pixel of the title's background, inside its corner, as drawn.
    const auto drawnTitle = [&]() {
        const QImage image = window->grabWindow();
        const qreal scale = static_cast<qreal>(image.width()) / window->width();
        const QPointF corner = sceneRect(file).topLeft() + QPointF(2, 2);
        return image.pixelColor(static_cast<int>(corner.x() * scale), static_cast<int>(corner.y() * scale));
    };
    const QColor bar = drawnTitle();

    // Hovered, no menu open: the hover tint, though the bar makes the
    // title its current one.
    QTest::mouseMove(window, sceneRect(file).center().toPoint());
    QTRY_VERIFY(file->property("hovered").toBool());
    QVERIFY(file->property("highlighted").toBool());
    QTRY_COMPARE(background->opacity(), 1.0);
    QCOMPARE(background->property("color").value<QColor>(), hover);
    QVERIFY(!file->property("selected").toBool());
    const QColor hovered = drawnTitle();
    QVERIFY2(channelDistance(hovered, drawnOver(hover, bar)) <= 2,
             qPrintable(QStringLiteral("drawn %1, hover %2 over %3")
                            .arg(hovered.name(), drawnOver(hover, bar).name(), bar.name())));
    QVERIFY2(contrastRatio(hovered, bar) >= 1.2,
             qPrintable(QStringLiteral("hover %1 on the bar %2").arg(hovered.name(), bar.name())));

    // Passed over: plain, though the bar may keep it current until the
    // pointer leaves the bar (offscreen, the bar has no hover events).
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 10));
    QTRY_VERIFY(!file->property("hovered").toBool());
    QTRY_VERIFY(!background->isVisible());

    // Open, under the pointer: the selection tint, which reads apart from
    // the hover.
    QTest::mouseMove(window, sceneRect(file).center().toPoint());
    QTRY_VERIFY(file->property("hovered").toBool());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(file).center().toPoint());
    QTRY_VERIFY(fileMenu->property("visible").toBool());
    QVERIFY(file->property("hovered").toBool());
    QTRY_COMPARE(background->property("color").value<QColor>(), selection);
    QTRY_COMPARE(background->opacity(), 1.0);
    const QColor open = drawnTitle();
    QVERIFY2(channelDistance(open, selection) <= 1,
             qPrintable(QStringLiteral("drawn %1, selection %2").arg(open.name(), selection.name())));
    QVERIFY2(channelDistance(open, hovered) >= 20,
             qPrintable(QStringLiteral("open %1, hovered %2").arg(open.name(), hovered.name())));

    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());

    // The keyboard on the bar, as after Alt, with no menu open: the
    // selection tint, the pointer off the bar.
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 10));
    QTRY_VERIFY(!file->property("hovered").toBool());
    QTRY_VERIFY(!background->isVisible());
    QMetaObject::invokeMethod(menuBar, "forceActiveFocus");
    QTRY_VERIFY(menuBar->property("activeFocus").toBool());
    if (file->property("highlighted").toBool()) {
        // Still the bar's current title from the pointer: Right and Left
        // come back to it.
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_Left);
    } else {
        QTest::keyClick(window, Qt::Key_Right);
    }
    QTRY_VERIFY(file->property("highlighted").toBool());
    QVERIFY(!fileMenu->property("visible").toBool());
    QTRY_VERIFY(file->property("keyboardCurrent").toBool());
    QTRY_COMPARE(background->opacity(), 1.0);
    QCOMPARE(background->property("color").value<QColor>(), selection);

    // Escape leaves the bar: plain.
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!file->property("highlighted").toBool());
    QTRY_VERIFY(!background->isVisible());
}

void UiMenusTest::comboDescriptionReadsOnTheHighlight_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
}

// A choice's description in a combo box's open list is the secondary
// colour, and on the highlighted row lightened or darkened to read on the
// highlight as drawn, over 5.5:1 in both themes, still a step under the
// choice's words: in Breeze Dark it was 4.4:1 there. It is a size smaller
// than the words, a little under them.
void UiMenusTest::comboDescriptionReadsOnTheHighlight() {
    QFETCH(bool, dark);
    const Scheme &scheme = dark ? kBreezeDark : kBreezeLight;
    const AppColorScheme colorScheme(scheme);
    QVERIFY(colorScheme.isSet());
    movePointerOffTheWindows();
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(describedComboHarnessQml(scheme),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/DescribedComboHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *tokens = qvariant_cast<QObject *>(root->property("tokens"));
    auto *combo = qvariant_cast<QQuickItem *>(root->property("combo"));
    QVERIFY(tokens != nullptr && combo != nullptr);
    const QColor secondary = tokens->property("textSecondary").value<QColor>();
    QObject *list = qvariant_cast<QObject *>(combo->property("popup"));
    QVERIFY(list != nullptr);

    // The list open on the third choice, whose description is the
    // longest, highlighted as the current one.
    QVERIFY(combo->setProperty("currentIndex", 2));
    combo->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(list->property("opened").toBool());
    QTRY_COMPARE(combo->property("highlightedIndex").toInt(), 2);

    // The list, as drawn: in a window of its own where menus are windows.
    QQuickItem *listContent = list->property("contentItem").value<QQuickItem *>();
    QVERIFY(listContent != nullptr && listContent->window() != nullptr);
    QQuickWindow *listWindow = listContent->window();
    const QImage image = listWindow->grabWindow();
    const qreal scale = static_cast<qreal>(image.width()) / listWindow->width();
    const auto drawnAt = [&](const QPointF &at) {
        return image.pixelColor(static_cast<int>(at.x() * scale), static_cast<int>(at.y() * scale));
    };
    for (int i = 0; i < combo->property("count").toInt(); ++i) {
        QQuickItem *row = nullptr;
        QVERIFY(QMetaObject::invokeMethod(list, "itemAt", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, i)));
        QVERIFY(row != nullptr);
        QQuickItem *words = childNamed(row, "appMenuItemLabel");
        QQuickItem *description = childNamed(row, "appMenuItemDescription");
        QVERIFY(words != nullptr && description != nullptr && description->isVisible());
        // A step smaller than the words, 2 px under them: at their size,
        // right under them, it read as a second name.
        const QFont wordsFont = words->property("font").value<QFont>();
        const QFont descriptionFont = description->property("font").value<QFont>();
        QCOMPARE(descriptionFont.pointSizeF(), tokens->property("smallPointSize").toReal());
        QVERIFY2(descriptionFont.pointSizeF() < wordsFont.pointSizeF(),
                 qPrintable(QStringLiteral("%1 pt under %2 pt").arg(descriptionFont.pointSizeF())
                                .arg(wordsFont.pointSizeF())));
        QCOMPARE(descriptionFont.family(), wordsFont.family());
        const qreal gap = sceneRect(description).top() - sceneRect(words).bottom();
        QVERIFY2(std::abs(gap - 2.0) <= 0.5, qPrintable(QStringLiteral("%1 px").arg(gap)));
        const QColor color = description->property("color").value<QColor>();
        if (i != 2) {
            QCOMPARE(color.name(), secondary.name());
            continue;
        }
        QVERIFY(row->property("highlighted").toBool());
        // The highlight as drawn, between the row's top edge and its words.
        const QRectF rowRect = sceneRect(row);
        const QColor fill = drawnAt(QPointF(rowRect.center().x(), (rowRect.top() + sceneRect(words).top()) / 2));
        // The highlight in the scheme's colours: dark on dark.
        QVERIFY2((relativeLuminance(fill) < 0.18) == dark
                     && contrastRatio(fill, QColor(QLatin1String{scheme.window})) > 1.1,
                 qPrintable(QStringLiteral("the highlight drawn %1").arg(fill.name())));
        const QColor ink = words->property("color").value<QColor>();
        const double ratio = contrastRatio(color, fill);
        const double inkRatio = contrastRatio(ink, fill);
        const QString where = QStringLiteral("description %1 at %2:1, words %3 at %4:1, on %5")
                                  .arg(color.name()).arg(ratio, 0, 'f', 2).arg(ink.name())
                                  .arg(inkRatio, 0, 'f', 2).arg(fill.name());
        QVERIFY2(ratio >= 5.5, qPrintable(where));
        QVERIFY2(ratio <= inkRatio * 0.8, qPrintable(where));
    }
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!list->property("visible").toBool());
}

void UiMenusTest::menuItemGlyphsGrowWithTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("glyph");
    QTest::addColumn<int>("gap");
    QTest::newRow("10 pt") << 10.0 << 16 << 5;
    QTest::newRow("24 pt") << 24.0 << 32 << 10;
    QTest::newRow("40 pt") << 40.0 << 32 << 16;
}

// A menu item's glyph grows with the font as its words do, from 16 px at
// the default font to 32 px and no larger, in the menu bar's menus and the
// context menus, and the gap to the words grows with the words: the row's
// spacing at the default font, a quarter of a line of the font above, at
// least `gap`. At the row's spacing, Previous and Next crowded their words
// at 24 pt, and at a quarter of the glyph, 8 px there, they still read
// pinched.
void UiMenusTest::menuItemGlyphsGrowWithTheFont() {
    QFETCH(qreal, pointSize);
    QFETCH(int, glyph);
    QFETCH(int, gap);
    ScopedApplicationFont font(pointSize);
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");

    // Every item of every menu bar menu, as declared.
    for (QObject *menu : menusOf(window)) {
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || item->inherits("QQuickMenuSeparator")) {
                continue;
            }
            const QString name = withoutMnemonic(item->property("text").toString());
            QCOMPARE(QQmlProperty::read(item, QStringLiteral("icon.width")).toInt(), glyph);
            QCOMPARE(QQmlProperty::read(item, QStringLiteral("icon.height")).toInt(), glyph);
            QVERIFY2(childNamed(item, "appMenuItemIcon") != nullptr, qPrintable(name));
        }
    }

    // As drawn: the glyph at its size, the words a spacing after it.
    const auto checkDrawn = [&](QObject *menu) {
        int glyphs = 0;
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || !item->isVisible() || item->inherits("QQuickMenuSeparator")
                || iconOf(item).isEmpty()) {
                continue;
            }
            const QString name = withoutMnemonic(item->property("text").toString());
            QQuickItem *icon = childNamed(item, "appMenuItemIcon");
            QQuickItem *label = childNamed(item, "appMenuItemLabel");
            QQuickItem *row = childNamed(item, "appMenuItemRow");
            QVERIFY2(icon != nullptr && label != nullptr && row != nullptr, qPrintable(name));
            QVERIFY2(icon->isVisible(), qPrintable(name));
            QCOMPARE(icon->width(), qreal(glyph));
            QCOMPARE(icon->height(), qreal(glyph));
            const qreal drawnGap = label->mapToItem(row, QPointF(0, 0)).x()
                - icon->mapToItem(row, QPointF(icon->width(), 0)).x();
            QObject *itemMenu = qvariant_cast<QObject *>(item->property("menu"));
            const qreal lineHeight = QFontMetricsF(itemMenu->property("font").value<QFont>()).height();
            const qreal expectedGap = std::max(5.0, qreal(std::lround(lineHeight / 4)));
            QVERIFY2(expectedGap >= gap, qPrintable(QStringLiteral("%1: %2").arg(name).arg(expectedGap)));
            if (pointSize <= 10.0) {
                QCOMPARE(expectedGap, qreal(gap));
            }
            QVERIFY2(qFuzzyCompare(drawnGap, expectedGap), qPrintable(QStringLiteral("%1: %2").arg(name).arg(drawnGap)));
            // The row holds the glyph.
            QVERIFY2(item->height() >= glyph + item->property("topPadding").toReal()
                                           + item->property("bottomPadding").toReal(),
                     qPrintable(name));
            ++glyphs;
        }
        QVERIFY(glyphs >= 3);
    };

    QObject *menuBar = menuBarOf(window);
    QObject *edit = menuNamed(window, "editMenu");
    QVERIFY(edit != nullptr);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(menuBarItemAt(menuBar, 1)).center().toPoint());
    QTRY_VERIFY(edit->property("opened").toBool());
    checkDrawn(edit);
    if (QTest::currentTestFailed()) {
        return;
    }
    QMetaObject::invokeMethod(edit, "close");
    QTRY_VERIFY(!edit->property("visible").toBool());

    // A context menu: the library's.
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRootCount", 1);
    main.libraryModel.setExpandedKeys({kArtistKey, kAlbumKey});
    main.libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree());
    QTRY_VERIFY(viewRow(window, "libraryView", 1) != nullptr);
    rightClick(window, viewRow(window, "libraryView", 1));
    QObject *library = nullptr;
    QTRY_VERIFY(QTest::qWaitFor([&]() {
        library = visibleMenu(window, QStringLiteral("libraryContextMenu"));
        return library != nullptr && library->property("opened").toBool();
    }));
    checkDrawn(library);
    QMetaObject::invokeMethod(library, "close");
    QTRY_VERIFY(!library->property("visible").toBool());
}

void UiMenusTest::shortcutsKeepAGapFromTheWords_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<qreal>("least");
    // About two lines of the font, as the default font's menus had: the
    // gap grows with the font as the words do.
    QTest::newRow("10 pt") << 10.0 << 30.0;
    QTest::newRow("24 pt") << 24.0 << 30.0 * 2.4;
}

// Every item's shortcut, and a context menu's key, keeps a gap from its
// words that grows with the font, on a menu's widest row too, where the
// menu is as wide as the two and the gap: the gap was the row's spacing and
// the submenu arrow's slot, 37 px at every font, so "Seek Backward" and
// "Shift+Left" read tight at 24 pt.
void UiMenusTest::shortcutsKeepAGapFromTheWords() {
    QFETCH(qreal, pointSize);
    QFETCH(qreal, least);
    ScopedApplicationFont font(pointSize);
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");

    // The gap of each shown item with a shortcut or a key: from where its
    // words end to where its shortcut begins.
    // `narrowest` takes the least of them, and `itemGap` the least the
    // items keep.
    qreal itemGap = 0;
    const auto checkGaps = [&](QObject *menu, const char *keyName, qreal &narrowest) {
        int keys = 0;
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || !item->isVisible() || item->inherits("QQuickMenuSeparator")) {
                continue;
            }
            QQuickItem *key = childNamed(item, keyName);
            QQuickItem *label = childNamed(item, "appMenuItemLabel");
            if (key == nullptr || !key->isVisible() || label == nullptr || key->width() <= 0) {
                continue;
            }
            const QString name = withoutMnemonic(item->property("text").toString());
            const qreal gap = sceneRect(key).left() - (sceneRect(label).left() + label->implicitWidth());
            // Two lines of the menu's font.
            QObject *itemMenu = qvariant_cast<QObject *>(item->property("menu"));
            QVERIFY(itemMenu != nullptr);
            itemGap = 2 * std::round(QFontMetricsF(itemMenu->property("font").value<QFont>()).height());
            QCOMPARE(item->property("shortcutGap").toReal(), itemGap);
            QVERIFY2(itemGap >= least, qPrintable(QStringLiteral("%1: %2").arg(name).arg(itemGap)));
            QVERIFY2(gap >= itemGap - 0.5, qPrintable(QStringLiteral("%1: %2 < %3").arg(name).arg(gap).arg(itemGap)));
            narrowest = std::min(narrowest, gap);
            ++keys;
        }
        QVERIFY2(keys >= 1, keyName);
    };

    // Every menu bar menu; the gap is the least on the widest row of one of
    // them: Edit's Redo, named for a removal, with the longest shortcut, as
    // reported. An item without a shortcut keeps no room for one, an
    // action with no binding too (Help's menu grew at 24 pt for none).
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRedoId", 8.0);
    bridge->setProperty("queueRedoKind", 2);
    QTRY_COMPARE(withoutMnemonic(menuItems(menuNamed(window, "editMenu")).value(1)->property("text").toString()),
                 QStringLiteral("Redo Remove from Queue"));
    QObject *menuBar = menuBarOf(window);
    const QList<QObject *> menus = menusOf(window);
    qreal narrowest = std::numeric_limits<qreal>::max();
    for (int index = 0; index < menus.size(); ++index) {
        QObject *menu = menus.at(index);
        bool hasShortcuts = false;
        for (QQuickItem *item : menuItems(menu)) {
            auto *action = item != nullptr ? qvariant_cast<QObject *>(item->property("action")) : nullptr;
            hasShortcuts = hasShortcuts || (action != nullptr && !shortcutText(shownShortcut(action)).isEmpty());
        }
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          sceneRect(menuBarItemAt(menuBar, index)).center().toPoint());
        QTRY_VERIFY(menu->property("opened").toBool());
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || !item->isVisible() || item->inherits("QQuickMenuSeparator")) {
                continue;
            }
            auto *action = qvariant_cast<QObject *>(item->property("action"));
            if (action == nullptr || shortcutText(shownShortcut(action)).isEmpty()) {
                QQuickItem *key = childNamed(item, "appMenuItemShortcut");
                QVERIFY2(key == nullptr || !key->isVisible(), qPrintable(item->property("text").toString()));
            }
        }
        if (!hasShortcuts) {
            QMetaObject::invokeMethod(menu, "close");
            QTRY_VERIFY(!menu->property("visible").toBool());
            continue;
        }
        checkGaps(menu, "appMenuItemShortcut", narrowest);
        if (QTest::currentTestFailed()) {
            return;
        }
        QMetaObject::invokeMethod(menu, "close");
        QTRY_VERIFY(!menu->property("visible").toBool());
    }
    // About the least on the widest row: the menu grows by no more (at
    // 10 pt the row's spacing and the arrow's slot are a pixel over it).
    QVERIFY2(narrowest <= itemGap + 2, qPrintable(QStringLiteral("%1, %2").arg(narrowest).arg(itemGap)));

    // The queue's context menu, whose keys are drawn where a shortcut goes.
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 1) != nullptr);
    rightClick(window, viewRow(window, "playlistView", 1));
    QObject *queue = nullptr;
    QTRY_VERIFY((queue = visibleMenu(window, QStringLiteral("playlistContextMenu"))) != nullptr);
    QTRY_VERIFY(queue->property("opened").toBool());
    qreal queueNarrowest = std::numeric_limits<qreal>::max();
    checkGaps(queue, "menuKeyHint", queueNarrowest);
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY2(queueNarrowest <= itemGap + 2,
             qPrintable(QStringLiteral("%1, %2").arg(queueNarrowest).arg(itemGap)));
    QMetaObject::invokeMethod(queue, "close");
    QTRY_VERIFY(!queue->property("visible").toBool());
}

// Every menu item in the app's sources is an AppMenuItem, or a component
// made from one, so every menu's glyphs follow the font; and its words
// show markup as text, with the mnemonic underlined.
void UiMenusTest::everyMenuItemIsAnAppMenuItem() {
    const QDir qml(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml"));
    QDirIterator files(qml.path(), {QStringLiteral("*.qml")}, QDir::Files, QDirIterator::Subdirectories);
    const QRegularExpression bareItem(QStringLiteral(R"((^|[^A-Za-z.])(Controls\.|T\.)?MenuItem\s*\{)"),
                                      QRegularExpression::MultilineOption);
    int files_ = 0;
    while (files.hasNext()) {
        const QString path = files.next();
        const QString file = qml.relativeFilePath(path);
        if (file == QStringLiteral("components/AppMenuItem.qml")) {
            continue;
        }
        QFile source(path);
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(source.readAll());
        QVERIFY2(!bareItem.match(text).hasMatch(), qPrintable(file));
        ++files_;
    }
    QVERIFY(files_ > 20);

    // At a large font, where a glyph is wider than Breeze's.
    ScopedApplicationFont font(24);
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    width: 300
    height: 200
    visible: true
    property alias menu: menu
    Components.AppMenu {
        id: menu
        Components.AppMenuItem { objectName: "markup"; text: "<b>Bold</b> && \"Q\" &Open"; icon.name: "document-open" }
        Components.AppMenu {
            title: "&More"
            Components.AppMenuItem { text: "&Inner" }
        }
    }
}
)QML"),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/AppMenuItemHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    QObject *menu = qvariant_cast<QObject *>(root->property("menu"));
    QMetaObject::invokeMethod(menu, "open");
    QTRY_VERIFY(menu->property("opened").toBool());
    QQuickItem *item = menuItems(menu).value(0);
    QQuickItem *submenuItem = menuItems(menu).value(1);
    QVERIFY(item != nullptr && submenuItem != nullptr);
    QQuickItem *label = childNamed(item, "appMenuItemLabel");
    QVERIFY(label != nullptr);
    // The menu makes a submenu's item, an AppMenuItem as well: its words
    // in the other items' column.
    QQuickItem *submenuLabel = childNamed(submenuItem, "appMenuItemLabel");
    QVERIFY(submenuLabel != nullptr);
    QTRY_COMPARE(submenuLabel->mapToScene(QPointF()).x(), label->mapToScene(QPointF()).x());
    // The words' own markup is escaped, and shows as text.
    QCOMPARE(label->property("text").toString(), QStringLiteral("&lt;b&gt;Bold&lt;/b&gt; &amp; &quot;Q&quot; Open"));
    // Alt held: the mnemonic, underlined, is the only markup.
    QVariant underlined;
    QVERIFY(QMetaObject::invokeMethod(item, "styledLabel", Q_RETURN_ARG(QVariant, underlined),
                                      Q_ARG(QVariant, QStringLiteral("<b>Bold</b> && \"Q\" &Open")),
                                      Q_ARG(QVariant, true)));
    QCOMPARE(underlined.toString(), QStringLiteral("&lt;b&gt;Bold&lt;/b&gt; &amp; &quot;Q&quot; <u>O</u>pen"));
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());
}

void UiMenusTest::marksShareTheGlyphColumn_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// In View's and Playback's menus, where no item has both a check mark and
// a glyph, marks and glyphs share one column, as in Breeze's widget menus:
// as wide as the wider, each centred in it, with every item's words on
// one edge a spacing after it. Each had a column of its own, which left a
// mark a glyph's width and two spacings from its words. The menus without
// marks keep their column where it was.
void UiMenusTest::marksShareTheGlyphColumn() {
    QFETCH(qreal, pointSize);
    ScopedApplicationFont font(pointSize);
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *menuBar = menuBarOf(window);

    // Where an item's words begin, in the item.
    const auto labelX = [](QQuickItem *item) {
        QQuickItem *label = childNamed(item, "appMenuItemLabel");
        return label != nullptr ? label->mapToItem(item, QPointF()).x() : -1.0;
    };
    // The words' left edge in a menu without marks: Edit's.
    QObject *edit = menuNamed(window, "editMenu");
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(menuBarItemAt(menuBar, 1)).center().toPoint());
    QTRY_VERIFY(edit->property("opened").toBool());
    QQuickItem *undo = menuItemWithText(edit, QStringLiteral("Undo"));
    QVERIFY(undo != nullptr);
    QQuickItem *undoGlyph = childNamed(undo, "appMenuItemIcon");
    QVERIFY(undoGlyph != nullptr);
    const qreal glyphColumnLeft = undoGlyph->mapToItem(undo, QPointF()).x();
    const qreal glyph = undoGlyph->width();
    const qreal plainWordsX = labelX(undo);
    QMetaObject::invokeMethod(edit, "close");
    QTRY_VERIFY(!edit->property("visible").toBool());

    const QList<std::pair<int, const char *>> menus{{2, "viewMenu"}, {3, "playbackMenu"}};
    for (const auto &[index, name] : menus) {
        QObject *menu = menuNamed(window, name);
        QVERIFY(menu != nullptr);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          sceneRect(menuBarItemAt(menuBar, index)).center().toPoint());
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(!menu->property("hasMarkedGlyphs").toBool());

        qreal wordsX = -1.0;
        qreal columnCentre = -1.0;
        qreal markWidth = 0.0;
        int marks = 0;
        int glyphs = 0;
        QList<QQuickItem *> columns;
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || !item->isVisible() || item->inherits("QQuickMenuSeparator")) {
                continue;
            }
            const QString text = QStringLiteral("%1: %2").arg(QLatin1String(name), item->property("text").toString());
            // Every item's words, the heading's too, on one edge.
            if (wordsX < 0) {
                wordsX = labelX(item);
            }
            QCOMPARE(labelX(item), wordsX);
            QQuickItem *column = childNamed(item, "appMenuItemGlyphColumn");
            QVERIFY2(column != nullptr && column->isVisible(), qPrintable(text));
            const qreal centre = column->mapToItem(item, QPointF(column->width() / 2, 0)).x();
            if (columnCentre < 0) {
                columnCentre = centre;
            }
            QCOMPARE(centre, columnCentre);
            if (item->property("checkable").toBool()) {
                auto *indicator = qvariant_cast<QQuickItem *>(item->property("indicator"));
                QVERIFY2(indicator != nullptr && indicator->isVisible(), qPrintable(text));
                markWidth = indicator->width();
                // The mark, centred in the column, its words a spacing on.
                QVERIFY2(std::abs(indicator->x() + indicator->width() / 2 - columnCentre) <= 0.5, qPrintable(text));
                const qreal gap = wordsX - (indicator->x() + indicator->width());
                // Closer than a glyph's width: with a column each, a glyph
                // and two spacings.
                QVERIFY2(gap > 0 && gap < glyph, qPrintable(QStringLiteral("%1: %2").arg(text).arg(gap)));
                ++marks;
            }
            if (!iconOf(item).isEmpty()) {
                QQuickItem *icon = childNamed(item, "appMenuItemIcon");
                QVERIFY2(icon != nullptr && icon->isVisible(), qPrintable(text));
                QCOMPARE(icon->width(), glyph);
                const qreal iconCentre = icon->mapToItem(item, QPointF(icon->width() / 2, 0)).x();
                QVERIFY2(std::abs(iconCentre - columnCentre) <= 0.5, qPrintable(text));
                ++glyphs;
            }
            // Where the glyphs of a menu without marks begin.
            QCOMPARE(column->mapToItem(item, QPointF()).x(), glyphColumnLeft);
            columns << column;
        }
        QVERIFY2(marks >= 3 && glyphs >= 1, name);
        // The column: the wider of mark and glyph.
        for (QQuickItem *column : std::as_const(columns)) {
            QCOMPARE(column->width(), std::max(markWidth, glyph));
        }
        QVERIFY(wordsX <= plainWordsX + std::max(0.0, markWidth - glyph));
        QMetaObject::invokeMethod(menu, "close");
        QTRY_VERIFY(!menu->property("visible").toBool());
    }
}

// A menu with an item that has both a check mark and a glyph gives each a
// column of its own, the mark first, as Breeze's item does.
void UiMenusTest::markedGlyphsKeepTwoColumns() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    width: 300
    height: 200
    visible: true
    property alias menu: menu
    Components.AppMenu {
        id: menu
        Components.AppMenuItem { objectName: "both"; text: "&Both"; checkable: true; icon.name: "media-playlist-shuffle" }
        Components.AppMenuItem { objectName: "mark"; text: "&Mark"; checkable: true }
        Components.AppMenuItem { objectName: "glyph"; text: "&Glyph"; icon.name: "document-open" }
    }
}
)QML"),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/MarkedGlyphsHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    QObject *menu = qvariant_cast<QObject *>(root->property("menu"));
    QMetaObject::invokeMethod(menu, "open");
    QTRY_VERIFY(menu->property("opened").toBool());
    QTRY_VERIFY(menu->property("hasMarkedGlyphs").toBool());
    const QList<QQuickItem *> items = menuItems(menu);
    QCOMPARE(items.size(), 3);
    qreal wordsX = -1.0;
    for (QQuickItem *item : items) {
        QQuickItem *label = childNamed(item, "appMenuItemLabel");
        QQuickItem *column = childNamed(item, "appMenuItemGlyphColumn");
        QVERIFY(label != nullptr && column != nullptr);
        if (wordsX < 0) {
            wordsX = label->mapToItem(item, QPointF()).x();
        }
        QCOMPARE(label->mapToItem(item, QPointF()).x(), wordsX);
        // The glyph's column, a glyph wide, after the mark's.
        QCOMPARE(column->width(), QQmlProperty::read(item, QStringLiteral("icon.width")).toReal());
        if (item->property("checkable").toBool()) {
            auto *indicator = qvariant_cast<QQuickItem *>(item->property("indicator"));
            QVERIFY(indicator != nullptr);
            QVERIFY2(indicator->x() + indicator->width() <= column->mapToItem(item, QPointF()).x(),
                     qPrintable(item->objectName()));
        }
    }
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());
}

// In a mirrored layout, as of a right-to-left language, Breeze draws its
// check mark on the right: the row reads from the right as well, the
// mark's column, the glyph, the words and the shortcut, so the mark sits in
// the column kept for it and the words read from the glyph.
void UiMenusTest::mirroredMenusReadFromTheRight() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import "components" as Components

ApplicationWindow {
    width: 400
    height: 300
    visible: true
    property alias shared: shared
    property alias separate: separate
    Components.AppMenu {
        id: shared
        Components.AppMenuItem {
            objectName: "mark"; text: "&Mark"; checkable: true; checked: true
            LayoutMirroring.enabled: true
        }
        Components.AppMenuItem {
            objectName: "glyph"
            LayoutMirroring.enabled: true
            action: Action { text: "&Glyph"; icon.name: "document-open"; shortcut: "Ctrl+O" }
        }
    }
    Components.AppMenu {
        id: separate
        Components.AppMenuItem {
            objectName: "both"; text: "&Both"; checkable: true; checked: true
            icon.name: "media-playlist-shuffle"
            LayoutMirroring.enabled: true
        }
        Components.AppMenuItem {
            objectName: "glyph"; text: "&Glyph"; icon.name: "document-open"
            LayoutMirroring.enabled: true
        }
    }
}
)QML"),
                      QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/MirroredMenuHarness.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root != nullptr, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));
    const auto left = [](QQuickItem *part, QQuickItem *item) { return part->mapToItem(item, QPointF()).x(); };
    const auto right = [](QQuickItem *part, QQuickItem *item) {
        return part->mapToItem(item, QPointF(part->width(), 0)).x();
    };
    for (const char *name : {"shared", "separate"}) {
        QObject *menu = qvariant_cast<QObject *>(root->property(name));
        QVERIFY(menu != nullptr);
        QMetaObject::invokeMethod(menu, "open");
        QTRY_VERIFY(menu->property("opened").toBool());
        for (QQuickItem *item : menuItems(menu)) {
            const QString what = QStringLiteral("%1: %2").arg(QLatin1String(name), item->objectName());
            QVERIFY2(item->property("mirrored").toBool(), qPrintable(what));
            QQuickItem *label = childNamed(item, "appMenuItemLabel");
            QQuickItem *column = childNamed(item, "appMenuItemGlyphColumn");
            QVERIFY(label != nullptr && column != nullptr);
            // The glyph's column right of the words, which align right.
            QVERIFY2(left(column, item) >= right(label, item), qPrintable(what));
            QCOMPARE(label->property("effectiveHorizontalAlignment").toInt(), int(Qt::AlignRight));
            QQuickItem *shortcut = childNamed(item, "appMenuItemShortcut");
            if (shortcut != nullptr && shortcut->isVisible()) {
                QVERIFY2(right(shortcut, item) <= left(label, item), qPrintable(what));
            }
            if (!item->property("checkable").toBool()) {
                continue;
            }
            auto *indicator = qvariant_cast<QQuickItem *>(item->property("indicator"));
            QVERIFY(indicator != nullptr && indicator->isVisible());
            if (qstrcmp(name, "shared") == 0) {
                // The mark, centred in the column it shares with the glyphs.
                const qreal centre = column->mapToItem(item, QPointF(column->width() / 2, 0)).x();
                QVERIFY2(std::abs(indicator->x() + indicator->width() / 2 - centre) <= 0.5, qPrintable(what));
            } else {
                // The mark in its own column, right of the glyph's.
                QVERIFY2(indicator->x() >= right(column, item), qPrintable(what));
            }
        }
        QMetaObject::invokeMethod(menu, "close");
        QTRY_VERIFY(!menu->property("visible").toBool());
    }
}

// On one of several selected rows, the queue's Remove acts on them all and
// says how many; on a row alone it keeps its words. Play plays the row
// the menu was opened on alone, and keeps its words either way.
void UiMenusTest::queueMenuNamesHowManyRowsItRemoves() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 2) != nullptr);

    const auto openOn = [&](int index) -> QObject * {
        rightClick(window, viewRow(window, "playlistView", index));
        QObject *menu = nullptr;
        if (!QTest::qWaitFor([&]() {
                menu = visibleMenu(window, QStringLiteral("playlistContextMenu"));
                return menu != nullptr && menu->property("opened").toBool();
            })) {
            return nullptr;
        }
        return menu;
    };
    const auto itemText = [](QObject *menu, const char *name) {
        QObject *item = menu->findChild<QObject *>(QLatin1String(name));
        return item != nullptr ? item->property("text").toString() : QString();
    };
    const auto close = [&](QObject *menu) {
        QMetaObject::invokeMethod(menu, "close");
        return QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); });
    };

    // One row: as before.
    QObject *menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(itemText(menu, "queueRemoveItem"), QStringLiteral("Remove from Queue"));
    QCOMPARE(itemText(menu, "queuePlayItem"), QStringLiteral("Play"));
    QVERIFY(close(menu));

    // Two of the three selected.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(viewRow(window, "playlistView", 0)).center().toPoint());
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                      sceneRect(viewRow(window, "playlistView", 1)).center().toPoint());
    menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(itemText(menu, "queueRemoveItem"), QStringLiteral("Remove 2 Tracks from Queue"));
    QCOMPARE(itemText(menu, "queuePlayItem"), QStringLiteral("Play"));
    QVERIFY(close(menu));

    // A row outside the selection, which the press selects alone.
    menu = openOn(2);
    QVERIFY(menu != nullptr);
    QCOMPARE(itemText(menu, "queueRemoveItem"), QStringLiteral("Remove from Queue"));
    QVERIFY(close(menu));

    // It removes what it names.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(viewRow(window, "playlistView", 0)).center().toPoint());
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                      sceneRect(viewRow(window, "playlistView", 1)).center().toPoint());
    bridge->setProperty("queueCommands", QStringList());
    menu = openOn(0);
    QVERIFY(menu != nullptr);
    QCOMPARE(itemText(menu, "queueRemoveItem"), QStringLiteral("Remove 2 Tracks from Queue"));
    QMetaObject::invokeMethod(menu->findChild<QObject *>(QStringLiteral("queueRemoveItem")), "triggered");
    QTRY_COMPARE(bridge->property("queueCommands").toStringList(), QStringList{QStringLiteral("remove 1,0")});
    QTRY_VERIFY(!menu->property("visible").toBool());
}

// On one of several selected rows, Move Up and Move Down move them all, so
// they say how many, as Remove does; on a row alone they keep their words.
// Each is enabled when a row of the run would move: a run stops only when
// it fills the start or the end of the queue.
void UiMenusTest::queueMenuNamesHowManyRowsItMovesAndWhetherAnyCan() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 2) != nullptr);

    const auto select = [&](int first, int second) {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          sceneRect(viewRow(window, "playlistView", first)).center().toPoint());
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                          sceneRect(viewRow(window, "playlistView", second)).center().toPoint());
    };
    const auto openOn = [&](int index) -> QObject * {
        rightClick(window, viewRow(window, "playlistView", index));
        QObject *menu = nullptr;
        if (!QTest::qWaitFor([&]() {
                menu = visibleMenu(window, QStringLiteral("playlistContextMenu"));
                return menu != nullptr && menu->property("opened").toBool();
            })) {
            return nullptr;
        }
        return menu;
    };
    const auto item = [](QObject *menu, const char *name) {
        return menu->findChild<QObject *>(QLatin1String(name));
    };
    const auto close = [&](QObject *menu) {
        QMetaObject::invokeMethod(menu, "close");
        return QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); });
    };
    const auto check = [&](QObject *menu, const QString &up, bool upEnabled, const QString &down,
                           bool downEnabled) {
        QObject *upItem = item(menu, "queueMoveUpItem");
        QObject *downItem = item(menu, "queueMoveDownItem");
        QVERIFY(upItem != nullptr && downItem != nullptr);
        QCOMPARE(upItem->property("text").toString(), up);
        QCOMPARE(upItem->property("enabled").toBool(), upEnabled);
        QCOMPARE(downItem->property("text").toString(), down);
        QCOMPARE(downItem->property("enabled").toBool(), downEnabled);
    };
    const QString moveUp = QStringLiteral("Move Up");
    const QString moveDown = QStringLiteral("Move Down");
    const QString moveTwoUp = QStringLiteral("Move 2 Tracks Up");
    const QString moveTwoDown = QStringLiteral("Move 2 Tracks Down");

    // A row alone: its own words, and it stops at either end.
    QObject *menu = openOn(1);
    QVERIFY(menu != nullptr);
    check(menu, moveUp, true, moveDown, true);
    QVERIFY(close(menu));
    menu = openOn(0);
    QVERIFY(menu != nullptr);
    check(menu, moveUp, false, moveDown, true);
    QVERIFY(close(menu));

    // The first and last rows, opened on either: each can move inward.
    for (const int row : {0, 2}) {
        select(0, 2);
        menu = openOn(row);
        QVERIFY(menu != nullptr);
        check(menu, moveTwoUp, true, moveTwoDown, true);
        QVERIFY(close(menu));
    }

    // A run at the start cannot move up, even from its lower row.
    select(0, 1);
    menu = openOn(1);
    QVERIFY(menu != nullptr);
    check(menu, moveTwoUp, false, moveTwoDown, true);
    QVERIFY(close(menu));

    // A run at the end cannot move down, even from its upper row.
    select(1, 2);
    menu = openOn(1);
    QVERIFY(menu != nullptr);
    check(menu, moveTwoUp, true, moveTwoDown, false);
    QVERIFY(close(menu));
}

// Play Next marks the rows the menu acts on, as Remove names them: the
// selection on one of several selected rows, else its own row. It says
// Remove from Play Next when every one is marked (Don't Play Next read as
// a promise that the track would not play next), and the Edit menu's Clear
// Play Next unmarks them all, while any is marked.
void UiMenusTest::queueMenuMarksItsRowsToPlayNextOrUnmarksThem() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 2) != nullptr);
    const auto openOn = [&](int index) -> QObject * {
        rightClick(window, viewRow(window, "playlistView", index));
        QObject *menu = nullptr;
        if (!QTest::qWaitFor([&]() {
                menu = visibleMenu(window, QStringLiteral("playlistContextMenu"));
                return menu != nullptr && menu->property("opened").toBool();
            })) {
            return nullptr;
        }
        return menu;
    };
    const auto playNextText = [](QObject *menu) {
        QObject *item = menu->findChild<QObject *>(QStringLiteral("queuePlayNextItem"));
        return item != nullptr ? item->property("text").toString() : QString();
    };
    // Breeze's "add next" to mark, and its "none" to unmark.
    const auto playNextIcon = [](QObject *menu) {
        QObject *item = menu->findChild<QObject *>(QStringLiteral("queuePlayNextItem"));
        return item != nullptr ? QQmlProperty::read(item, QStringLiteral("icon.name")).toString() : QString();
    };
    const auto trigger = [](QObject *menu) {
        QMetaObject::invokeMethod(menu->findChild<QObject *>(QStringLiteral("queuePlayNextItem")), "triggered");
        return QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); });
    };
    QObject *clear = window->findChild<QObject *>(QStringLiteral("clearPlayNextAction"));
    QVERIFY(clear != nullptr);
    QVERIFY(!clear->property("enabled").toBool());

    // A row alone.
    bridge->setProperty("queueCommands", QStringList());
    QObject *menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(playNextText(menu), QStringLiteral("Play Next"));
    QCOMPARE(playNextIcon(menu), QStringLiteral("media-playlist-append-next"));
    QVERIFY(trigger(menu));
    QCOMPARE(bridge->property("queueCommands").toStringList(), QStringList{QStringLiteral("play next 1")});

    // Two of three selected, one of them marked: it marks them, and names
    // how many, as Move and Remove do.
    bridge->setProperty("playNextPlaces", QVariantMap{{QStringLiteral("1"), 1}});
    QTRY_VERIFY(clear->property("enabled").toBool());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      sceneRect(viewRow(window, "playlistView", 0)).center().toPoint());
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                      sceneRect(viewRow(window, "playlistView", 1)).center().toPoint());
    bridge->setProperty("queueCommands", QStringList());
    menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(playNextText(menu), QStringLiteral("Play 2 Tracks Next"));
    QCOMPARE(playNextIcon(menu), QStringLiteral("media-playlist-append-next"));
    QVERIFY(trigger(menu));
    QCOMPARE(bridge->property("queueCommands").toStringList(), QStringList{QStringLiteral("play next 0,1")});

    // Both marked: it unmarks them.
    bridge->setProperty("playNextPlaces",
                        QVariantMap{{QStringLiteral("1"), 1}, {QStringLiteral("0"), 2}});
    menu = openOn(0);
    QVERIFY(menu != nullptr);
    QCOMPARE(playNextText(menu), QStringLiteral("Remove 2 Tracks from Play Next"));
    QCOMPARE(playNextIcon(menu), QStringLiteral("dialog-cancel"));
    // The marks change while the menu is open, as when a marked row starts.
    bridge->setProperty("playNextPlaces", QVariantMap{{QStringLiteral("1"), 1}});
    QTRY_COMPARE(playNextText(menu), QStringLiteral("Play 2 Tracks Next"));
    QCOMPARE(playNextIcon(menu), QStringLiteral("media-playlist-append-next"));
    bridge->setProperty("playNextPlaces",
                        QVariantMap{{QStringLiteral("1"), 1}, {QStringLiteral("0"), 2}});
    QTRY_COMPARE(playNextText(menu), QStringLiteral("Remove 2 Tracks from Play Next"));
    QVERIFY(trigger(menu));

    // The row outside the selection, which is not marked.
    menu = openOn(2);
    QVERIFY(menu != nullptr);
    QCOMPARE(playNextText(menu), QStringLiteral("Play Next"));
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());

    // A marked row alone unmarks it, without a count.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      sceneRect(viewRow(window, "playlistView", 1)).center().toPoint());
    menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(playNextText(menu), QStringLiteral("Remove from Play Next"));
    QCOMPARE(playNextIcon(menu), QStringLiteral("dialog-cancel"));
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());

    bridge->setProperty("queueCommands", QStringList());
    QMetaObject::invokeMethod(clear, "trigger");
    QCOMPARE(bridge->property("queueCommands").toStringList(), QStringList{QStringLiteral("clear play next")});
}

// Show in Library shows the library's tree, not a jump arrow, in the
// queue's menu and the search result's (tst_search_palette), from Breeze
// and Breeze Dark alike.
void UiMenusTest::showInLibraryShowsTheLibraryTree() {
    const QString icon = QStringLiteral("view-list-tree");
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        const QString file = QStringLiteral("icons/%1/actions/16/%2.svg").arg(theme, icon);
        QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation, file).isEmpty(), qPrintable(file));
    }

    const auto iconsNamed = [](const char *file) {
        QFile source(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/") + QLatin1String(file));
        if (!source.open(QIODevice::ReadOnly)) {
            return QStringList();
        }
        const QString text = QString::fromUtf8(source.readAll());
        const QRegularExpression item(
            QStringLiteral("\"Show in Library\"\\)\\s*\\n(?:\\s*//[^\\n]*\\n)*\\s*icon\\.name:\\s*\"([^\"]+)\""));
        QStringList names;
        for (const QRegularExpressionMatch &match : item.globalMatch(text)) {
            names << match.captured(1);
        }
        return names;
    };
    QCOMPARE(iconsNamed("panes/QueuePane.qml"), QStringList{icon});
    QCOMPARE(iconsNamed("dialogs/GlobalSearchDialog.qml"), QStringList{icon});
}

// Clear Queue shows Breeze's broom, a line glyph of the weight of Undo's,
// Redo's and Find's beside it (checkMenusListTheirItemsInOrder), which
// Breeze and Breeze Dark both have at 16 px.
void UiMenusTest::clearQueueShowsALineGlyph() {
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        const QString file = QStringLiteral("icons/%1/actions/16/edit-clear-all.svg").arg(theme);
        QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation, file).isEmpty(), qPrintable(file));
    }
    QFile main(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/Main.qml"));
    QVERIFY(main.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(main.readAll());
    const qsizetype action = text.indexOf(QStringLiteral("id: clearQueueAction"));
    QVERIFY(action >= 0);
    const qsizetype icon = text.indexOf(QStringLiteral("icon.name:"), action);
    QVERIFY(icon >= 0);
    QCOMPARE(text.mid(icon, text.indexOf(QLatin1Char('\n'), icon) - icon),
             QStringLiteral("icon.name: \"edit-clear-all\""));
}

// Remove from Play Next and Clear Play Next show Breeze's line glyph for
// "none", which Breeze and Breeze Dark both have at 16 px: not a forward
// chevron, a filled badge or Remove's red cross.
void UiMenusTest::unmarkingShowsTheNoneGlyph() {
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        const QString file = QStringLiteral("icons/%1/actions/16/dialog-cancel.svg").arg(theme);
        QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation, file).isEmpty(), qPrintable(file));
    }
}

// Play Next shows Breeze's "add next" to a list, which Breeze and Breeze
// Dark both have at 16 px: the pair of Add to Queue's "add at the end",
// not a bare forward chevron, which echoed the queue menu's Move Up and
// Move Down.
void UiMenusTest::playNextShowsTheAddNextGlyph() {
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        const QString file = QStringLiteral("icons/%1/actions/16/media-playlist-append-next.svg").arg(theme);
        QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation, file).isEmpty(), qPrintable(file));
    }
}

void UiMenusTest::checkMenusListTheirItemsInOrder(QQuickWindow *window) {

    QCOMPARE(rowsOf(menuNamed(window, "fileMenu")),
             (QStringList{
                 QStringLiteral("item|Open Files…|%1|document-open").arg(standardKey(QKeySequence::Open)),
                 QStringLiteral("item|Add Files to Queue…||media-playlist-append"),
                 QStringLiteral("item|Add Folder to Queue…||folder-add"),
                 QStringLiteral("sep"),
                 // Adding a folder changes the library; it is not one of
                 // the two that play it.
                 QStringLiteral("item|Add Library Folder…||folder-music-symbolic"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Play Whole Library||media-playback-start"),
                 QStringLiteral("item|Add Whole Library to Queue||media-playlist-append"),
                 QStringLiteral("item|Library Properties||document-properties"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Quit|%1|application-exit").arg(standardKey(QKeySequence::Quit)),
             }));
    QCOMPARE(rowsOf(menuNamed(window, "editMenu")),
             (QStringList{
                 QStringLiteral("item|Undo|%1|edit-undo").arg(standardKey(QKeySequence::Undo)),
                 QStringLiteral("item|Redo|%1|edit-redo").arg(standardKey(QKeySequence::Redo)),
                 QStringLiteral("sep"),
                 // A pair: each names what it searches, the palette's
                 // Library and the queue, with one glyph (Breeze has no
                 // find glyph for either; go-jump beside the magnifier did
                 // not read as one of two).
                 QStringLiteral("item|Find in Library…|%1|edit-find").arg(standardKey(QKeySequence::Find)),
                 // Winamp's Jump to File was J.
                 QStringLiteral("item|Find in Queue…|Ctrl+J|edit-find"),
                 QStringLiteral("sep"),
                 // A line glyph, as the others' (edit-clear-list's is a
                 // filled badge); Breeze and Breeze Dark both have it.
                 QStringLiteral("item|Clear Queue||edit-clear-all"),
                 // The feature's name, as the queue's Remove from Play
                 // Next has it ("Marks" was a word no other place used),
                 // with that item's glyph.
                 QStringLiteral("item|Clear Play Next||dialog-cancel"),
             }));
    QCOMPARE(rowsOf(menuNamed(window, "viewMenu")),
             (QStringList{
                 QStringLiteral("item|Open Visualization Viewer|F11|view-media-visualization"),
                 QStringLiteral("item|Open Album Art Viewer|Shift+F11|view-preview"),
                 QStringLiteral("sep"),
                 QStringLiteral("heading|Visualization"),
                 QStringLiteral("radio|Spectrogram|Ctrl+1|"),
                 QStringLiteral("radio|Waveform|Ctrl+2|"),
                 QStringLiteral("sep"),
                 QStringLiteral("check|Show Level Meter||"),
                 QStringLiteral("check|Show Frequency and Time Scale||"),
                 // The plot's two, each with a line glyph (with Reset
                 // Zoom's alone, the pair read as a command and a stray),
                 // then the queue's.
                 QStringLiteral("sep"),
                 QStringLiteral("item|Reset Zoom|Ctrl+0|zoom-original"),
                 QStringLiteral("item|Follow Playhead|F|go-jump"),
                 QStringLiteral("sep"),
                 // The panes' own, last, in one section rather than two of
                 // one item each.
                 QStringLiteral("check|Follow Current Track in Queue||"),
                 QStringLiteral("check|Lock Panes||"),
             }));
    QCOMPARE(rowsOf(menuNamed(window, "playbackMenu")),
             (QStringList{
                 QStringLiteral("item|Play|Space|media-playback-start"),
                 QStringLiteral("item|Stop|Ctrl+Shift+Space|media-playback-stop"),
                 QStringLiteral("item|Previous|Ctrl+Left|media-skip-backward"),
                 QStringLiteral("item|Next|Ctrl+Right|media-skip-forward"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Seek Backward|Shift+Left|media-seek-backward"),
                 QStringLiteral("item|Seek Forward|Shift+Right|media-seek-forward"),
                 QStringLiteral("sep"),
                 QStringLiteral("check|Shuffle||"),
                 QStringLiteral("sep"),
                 QStringLiteral("heading|Repeat"),
                 QStringLiteral("radio|Off||"),
                 QStringLiteral("radio|One Track||"),
                 QStringLiteral("radio|Whole Queue||"),
                 QStringLiteral("sep"),
                 // No glyphs: Breeze has no pair that names volume and
                 // reads apart at 16 px.
                 QStringLiteral("item|Volume Up|Alt+Up|"),
                 QStringLiteral("item|Volume Down|Alt+Down|"),
                 QStringLiteral("check|Mute|Ctrl+Shift+M|"),
             }));
    QCOMPARE(rowsOf(menuNamed(window, "settingsMenu")),
             (QStringList{
                 // KDE's place for it, with the board's Ctrl+Alt+, (#458).
                 QStringLiteral("item|Configure Keyboard Shortcuts…|Ctrl+Alt+,|configure-shortcuts"),
                 QStringLiteral("item|Configure Ferrous…|%1|configure").arg(standardKey(QKeySequence::Preferences)),
             }));
    QCOMPARE(rowsOf(menuNamed(window, "helpMenu")),
             (QStringList{
                 QStringLiteral("item|Report Bug…||tools-report-bug"),
                 QStringLiteral("item|Diagnostics…||view-list-details"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|About Ferrous||qrc:/icons/hicolor/16x16/apps/ferrous.svg"),
                 QStringLiteral("item|About KDE||kde"),
             }));
    // The app icon's drawing is built in.
    QVERIFY(QFile::exists(QStringLiteral(":/icons/hicolor/16x16/apps/ferrous.svg")));
}

void UiMenusTest::checkWordingIsTitleCaseWithOneCharacterEllipsis(MainWindowFixture &main) {
    QQuickWindow *window = main.window;
    LibraryTreeModel &libraryModel = main.libraryModel;
    libraryModel.setExpandedKeys({kArtistKey, kAlbumKey});
    libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree());

    QList<QObject *> menus = menusOf(window);
    menus << window->findChildren<QObject *>(QStringLiteral("playlistContextMenu"));
    menus << window->findChildren<QObject *>(QStringLiteral("libraryContextMenu"));
    QCOMPARE(menus.size(), 8);
    int clearQueueItems = 0;
    for (QObject *menu : std::as_const(menus)) {
        for (QQuickItem *item : menuItems(menu)) {
            if (item == nullptr || item->inherits("QQuickMenuSeparator")) {
                continue;
            }
            const QString text = withoutMnemonic(item->property("text").toString());
            QVERIFY2(!text.contains(QStringLiteral("...")), qPrintable(text));
            QVERIFY2(!text.contains(QStringLiteral("Playlist"), Qt::CaseInsensitive), qPrintable(text));
            QVERIFY2(isTitleCase(text), qPrintable(text));
            if (text == QStringLiteral("Clear Queue")) {
                ++clearQueueItems;
            }
        }
    }
    // In one menu only: Edit.
    QCOMPARE(clearQueueItems, 1);
    for (QObject *action : actionsOf(window)) {
        if (action->parent() != window) {
            continue;
        }
        const QString text = withoutMnemonic(action->property("text").toString());
        QVERIFY2(!text.contains(QStringLiteral("...")), qPrintable(text));
        QVERIFY2(!text.contains(QStringLiteral("Playlist"), Qt::CaseInsensitive), qPrintable(text));
        QVERIFY2(isTitleCase(text), qPrintable(text));
    }
}

void UiMenusTest::checkPlayPauseItemNamesWhatItDoes(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QQuickItem *item = menuItems(menuNamed(window, "playbackMenu")).value(0);
    QVERIFY(item != nullptr);

    QCOMPARE(withoutMnemonic(item->property("text").toString()), QStringLiteral("Play"));
    QCOMPARE(iconOf(item), QStringLiteral("media-playback-start"));
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(withoutMnemonic(item->property("text").toString()), QStringLiteral("Pause"));
    QCOMPARE(iconOf(item), QStringLiteral("media-playback-pause"));
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(withoutMnemonic(item->property("text").toString()), QStringLiteral("Play"));
}

void UiMenusTest::checkHeadingsAreTextThatIsNotPicked(QQuickWindow *window) {
    QObject *playback = menuNamed(window, "playbackMenu");
    QObject *view = menuNamed(window, "viewMenu");
    QMetaObject::invokeMethod(playback, "open");
    QTRY_VERIFY(playback->property("opened").toBool());

    for (const auto &[menu, name, firstChoice] :
         {std::tuple{playback, "repeatHeading", QStringLiteral("Off")},
          std::tuple{view, "visualizationHeading", QStringLiteral("Spectrogram")}}) {
        auto *heading = menu->findChild<QQuickItem *>(QString::fromLatin1(name));
        QVERIFY2(heading != nullptr, name);
        // Not a disabled item: an enabled one that cannot be picked.
        QVERIFY(heading->isEnabled());
        QCOMPARE(heading->opacity(), 1.0);
        QVERIFY(!heading->property("hoverEnabled").toBool());
        QVERIFY(!heading->activeFocusOnTab());
        QCOMPARE(heading->property("focusPolicy").toInt(), int(Qt::NoFocus));
        QVERIFY(qvariant_cast<QObject *>(heading->property("action")) == nullptr);
        QCOMPARE(heading->property("font").value<QFont>().weight(), QFont::DemiBold);

        // In the text colour of the items under it, at full opacity.
        QQuickItem *choice = menuItemWithText(menu, firstChoice);
        QVERIFY(choice != nullptr);
        QQuickItem *headingText = textItem(heading, heading->property("text").toString());
        QQuickItem *choiceText = textItem(choice, withoutMnemonic(choice->property("text").toString()));
        if (menu == playback) {
            QVERIFY(headingText != nullptr && choiceText != nullptr);
            QCOMPARE(headingText->property("color").value<QColor>(), choiceText->property("color").value<QColor>());
            QCOMPARE(headingText->opacity(), 1.0);
            // In the text column, where the items' text starts.
            QCOMPARE(sceneRect(headingText).left(), sceneRect(choiceText).left());
            // Low in its row, near the items it heads.
            QVERIFY(sceneRect(headingText).center().y() > sceneRect(heading).center().y());
        }

        // A heading to assistive technology, not an item to pick.
        QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(heading);
        QVERIFY(iface != nullptr);
        QCOMPARE(iface->role(), QAccessible::Heading);
        QCOMPARE(iface->text(QAccessible::Name), heading->property("text").toString());
        // The choices say what they choose.
        QAccessibleInterface *choiceInterface = QAccessible::queryAccessibleInterface(choice);
        QVERIFY(choiceInterface != nullptr);
        QCOMPARE(choiceInterface->text(QAccessible::Description), heading->property("text").toString());
    }
    QMetaObject::invokeMethod(playback, "close");
}

void UiMenusTest::checkHeadingsAreSkippedByThePointerAndTheKeyboard(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QObject *menu = menuNamed(window, "playbackMenu");
    auto *heading = menu->findChild<QQuickItem *>(QStringLiteral("repeatHeading"));
    QQuickItem *shuffle = menuItemWithText(menu, QStringLiteral("Shuffle"));
    QQuickItem *off = menuItemWithText(menu, QStringLiteral("Off"));
    QVERIFY(heading != nullptr && shuffle != nullptr && off != nullptr);

    // A queue, for Next to be an item the keys reach.
    bridge->setProperty("queueLength", 3);
    const auto emptyQueue = qScopeGuard([bridge] { bridge->setProperty("queueLength", 0); });
    QMetaObject::invokeMethod(menu, "open");
    QTRY_VERIFY(menu->property("opened").toBool());
    QQuickWindow *menuWindow = heading->window();
    QVERIFY(menuWindow != nullptr);

    // The pointer: no highlight, and a click neither picks nor closes.
    const QPoint headingAt = heading->mapToScene(QPointF(heading->width() / 2, heading->height() / 2)).toPoint();
    QTest::mouseMove(menuWindow, headingAt);
    QTest::qWait(50);
    QVERIFY(!heading->property("highlighted").toBool());
    QSignalSpy triggered(heading, SIGNAL(triggered()));
    QTest::mouseClick(menuWindow, Qt::LeftButton, Qt::NoModifier, headingAt);
    QTest::qWait(50);
    QCOMPARE(triggered.count(), 0);
    QVERIFY(menu->property("visible").toBool());
    QCOMPARE(bridge->property("repeatMode").toInt(), 0);

    // The keyboard goes from Shuffle to Off and back.
    menu->setProperty("currentIndex", indexOfItem(menu, shuffle));
    QTRY_COMPARE(menu->property("currentIndex").toInt(), indexOfItem(menu, shuffle));
    QTest::keyClick(menuWindow, Qt::Key_Down);
    QTRY_COMPARE(menu->property("currentIndex").toInt(), indexOfItem(menu, off));
    QVERIFY(off->hasActiveFocus());
    QTest::keyClick(menuWindow, Qt::Key_Up);
    QTRY_COMPARE(menu->property("currentIndex").toInt(), indexOfItem(menu, shuffle));
    QVERIFY(shuffle->hasActiveFocus());
    // And over separators and disabled items, as in KDE's other menus:
    // nothing plays, so there is nothing to seek in.
    QQuickItem *wholeQueue = menuItemWithText(menu, QStringLiteral("Whole Queue"));
    QQuickItem *volumeUp = menuItemWithText(menu, QStringLiteral("Volume Up"));
    QQuickItem *next = menuItemWithText(menu, QStringLiteral("Next"));
    QVERIFY(wholeQueue != nullptr && volumeUp != nullptr && next != nullptr);
    menu->setProperty("currentIndex", indexOfItem(menu, wholeQueue));
    QTRY_VERIFY(wholeQueue->hasActiveFocus());
    QTest::keyClick(menuWindow, Qt::Key_Down);
    QTRY_COMPARE(menu->property("currentIndex").toInt(), indexOfItem(menu, volumeUp));
    QVERIFY(volumeUp->hasActiveFocus());
    QVERIFY(!menuItemWithText(menu, QStringLiteral("Seek Forward"))->isEnabled());
    menu->setProperty("currentIndex", indexOfItem(menu, next));
    QTRY_VERIFY(next->hasActiveFocus());
    QTest::keyClick(menuWindow, Qt::Key_Down);
    QTRY_COMPARE(menu->property("currentIndex").toInt(), indexOfItem(menu, shuffle));
    QTest::keyClick(menuWindow, Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());
}

void UiMenusTest::checkRepeatRadiosFollowTheBackendAndSetIt(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    const QList<QObject *> radios{child(window, "repeatOffAction"), child(window, "repeatOneAction"),
                                  child(window, "repeatAllAction")};
    for (QObject *radio : radios) {
        QVERIFY(radio != nullptr);
    }
    const auto checkedIndex = [&]() {
        int index = -1;
        for (qsizetype i = 0; i < radios.size(); ++i) {
            if (radios.at(i)->property("checked").toBool()) {
                if (index >= 0) {
                    return -2;
                }
                index = static_cast<int>(i);
            }
        }
        return index;
    };
    QCOMPARE(checkedIndex(), 0);

    // The backend's mode, however it changed.
    bridge->setProperty("repeatMode", 2);
    QTRY_COMPARE(checkedIndex(), 2);
    bridge->setProperty("repeatMode", 1);
    QTRY_COMPARE(checkedIndex(), 1);

    // A choice sets the backend, and stays the only one.
    QMetaObject::invokeMethod(radios.at(2), "trigger");
    QTRY_COMPARE(bridge->property("repeatMode").toInt(), 2);
    QCOMPARE(checkedIndex(), 2);
    QMetaObject::invokeMethod(radios.at(0), "trigger");
    QTRY_COMPARE(bridge->property("repeatMode").toInt(), 0);
    QCOMPARE(checkedIndex(), 0);
    // Picking the chosen one keeps it.
    QMetaObject::invokeMethod(radios.at(0), "trigger");
    QCOMPARE(bridge->property("repeatMode").toInt(), 0);
    QCOMPARE(checkedIndex(), 0);

    // Shuffle is a checkbox of its own.
    QObject *shuffle = child(window, "shuffleAction");
    QMetaObject::invokeMethod(shuffle, "trigger");
    QTRY_VERIFY(bridge->property("shuffleEnabled").toBool());
    QVERIFY(shuffle->property("checked").toBool());
    QCOMPARE(checkedIndex(), 0);
}

void UiMenusTest::checkVisualizationRadiosFollowThePlotSwitch(QQuickWindow *window) {
    QObject *viewer = child(window, "viewerController");
    QObject *spectrogram = child(window, "spectrogramModeAction");
    QObject *waveform = child(window, "waveformModeAction");
    QQuickItem *spectrogramButton = named(window, "visualizationModeButton0");
    QQuickItem *waveformButton = named(window, "visualizationModeButton1");
    QVERIFY(viewer != nullptr && spectrogram != nullptr && waveform != nullptr);
    QVERIFY(spectrogramButton != nullptr && waveformButton != nullptr);
    QVERIFY(spectrogram->property("checked").toBool());
    QVERIFY(!waveform->property("checked").toBool());

    // The menu moves the plot's switch.
    QMetaObject::invokeMethod(waveform, "trigger");
    QTRY_COMPARE(viewer->property("visualizationMode").toInt(), 1);
    QVERIFY(waveformButton->property("checked").toBool());
    QVERIFY(!spectrogramButton->property("checked").toBool());
    QVERIFY(waveform->property("checked").toBool());
    QVERIFY(!spectrogram->property("checked").toBool());

    // The switch moves the menu.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(spectrogramButton).center().toPoint());
    QTRY_COMPARE(viewer->property("visualizationMode").toInt(), 0);
    QVERIFY(spectrogram->property("checked").toBool());
    QVERIFY(!waveform->property("checked").toBool());

    // And the shortcuts, again and again.
    window->contentItem()->forceActiveFocus();
    for (int i = 0; i < 3; ++i) {
        QTest::keyClick(window, Qt::Key_2, Qt::ControlModifier);
        QTRY_COMPARE(viewer->property("visualizationMode").toInt(), 1);
        QVERIFY(waveform->property("checked").toBool());
        QVERIFY(!spectrogram->property("checked").toBool());
        QTest::keyClick(window, Qt::Key_1, Qt::ControlModifier);
        QTRY_COMPARE(viewer->property("visualizationMode").toInt(), 0);
        QVERIFY(spectrogram->property("checked").toBool());
        QVERIFY(!waveform->property("checked").toBool());
    }

    // The viewers repeat them.
    const QVariantList viewerActions = window->property("viewerActions").toList();
    QVERIFY(viewerActions.contains(QVariant::fromValue(spectrogram)));
    QVERIFY(viewerActions.contains(QVariant::fromValue(waveform)));
}

void UiMenusTest::checkScaleItemIsOffInWaveformMode(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QObject *viewer = child(window, "viewerController");
    QObject *scale = child(window, "showScaleAction");
    QObject *meter = child(window, "showLevelMeterAction");
    QQuickItem *scaleItem = menuItemWithText(menuNamed(window, "viewMenu"), QStringLiteral("Show Frequency and Time Scale"));
    QVERIFY(scale != nullptr && meter != nullptr && scaleItem != nullptr);

    QVERIFY(scale->property("enabled").toBool());
    QVERIFY(scaleItem->isEnabled());
    QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 1));
    QTRY_VERIFY(!scale->property("enabled").toBool());
    QVERIFY(!scaleItem->isEnabled());
    // The level meter is both plots'.
    QVERIFY(meter->property("enabled").toBool());
    QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 0));
    QTRY_VERIFY(scale->property("enabled").toBool());

    // The checkboxes set the backend and follow it.
    QVERIFY(!scale->property("checked").toBool());
    QMetaObject::invokeMethod(scale, "trigger");
    QTRY_VERIFY(bridge->property("showSpectrogramScale").toBool());
    QVERIFY(scale->property("checked").toBool());
    bridge->setProperty("showSpectrogramScale", false);
    QTRY_VERIFY(!scale->property("checked").toBool());

    QVERIFY(!meter->property("checked").toBool());
    QMetaObject::invokeMethod(meter, "trigger");
    QTRY_VERIFY(bridge->property("showLevelMeter").toBool());
    QVERIFY(meter->property("checked").toBool());
    bridge->setProperty("showLevelMeter", false);
    QTRY_VERIFY(!meter->property("checked").toBool());
}

// The level meter as part of the plot: its column runs out to the pane's
// edge, which is the window's and the right edge of the queue's scrollbar
// above the pane, with no strip of the plot's floor beside it; its column
// is far wider than the scrollbar's thumb, and nothing of either overlaps
// the other. Its fill is the plot set's meterFill, the app icon's magenta on
// the spectrogram. It is one meter for both visualization modes, of the
// same input, scale and marks, so one signal reads the same in either:
// only its colours change, its geometry the same in both.
void UiMenusTest::checkLevelMeterIsPartOfThePlot(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QObject *viewer = child(window, "viewerController");
    bridge->setProperty("showLevelMeter", true);
    // A queue longer than its view, scrolled to its end: the thumb at the
    // bottom of its lane, as near the meter as it comes.
    bridge->setProperty("queueRows", sampleQueueRows(200));
    bridge->setProperty("queueLength", 200);
    auto *meter = qobject_cast<LevelMeterItem *>(child(window, "levelMeter"));
    auto *scrollBar = qobject_cast<QQuickItem *>(child(window, "queueScrollBar"));
    auto *queueView = qobject_cast<QQuickItem *>(child(window, "playlistView"));
    QVERIFY(viewer != nullptr && meter != nullptr && scrollBar != nullptr && queueView != nullptr);
    QTRY_VERIFY(meter->isVisible() && meter->width() > 0);
    QTRY_VERIFY(scrollBar->isVisible() && scrollBar->width() > 0);
    QVERIFY(QMetaObject::invokeMethod(queueView, "positionViewAtEnd"));
    QTRY_VERIFY(scrollBar->property("position").toReal() + scrollBar->property("size").toReal() > 0.999);
    QQuickItem *thumb = nullptr;
    QTRY_VERIFY((thumb = childNamed(scrollBar, "laneScrollBarThumb")) != nullptr
                && thumb->isVisible());
    const auto sceneRect = [](QQuickItem *item) {
        return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    };

    // The pane's edge, the window's, and the scrollbar's lane's.
    const QRectF meterRect = sceneRect(meter);
    const QRectF laneRect = sceneRect(scrollBar);
    const QRectF thumbRect = sceneRect(thumb);
    QCOMPARE(meterRect.right(), double(window->width()));
    QVERIFY2(std::abs(meterRect.right() - laneRect.right()) < 1.0,
             qPrintable(QStringLiteral("meter ends at %1, the lane at %2").arg(meterRect.right()).arg(laneRect.right())));
    QCOMPARE(meter->implicitWidth(), LevelMeterItem::kColumnWidth);
    // The track out to that edge, and on it a 6 px body: a ladder of 3 px
    // rungs on a 4 px pitch rather than a solid bar, which tells it from
    // the scrollbar's solid thumb (2 px rungs on a 3 px pitch read as a
    // hatch).
    QCOMPARE(LevelMeterItem::kTrackLeft + LevelMeterItem::kTrackWidth, meter->width());
    QCOMPARE(LevelMeterItem::kBodyWidth, 6.0);
    QCOMPARE(LevelMeterItem::kRungHeight, 3.0);
    QCOMPARE(LevelMeterItem::kRungPitch, 4.0);
    // Neither overlaps the other: the thumb ends above the pane.
    QVERIFY2(!meterRect.intersects(laneRect) && !meterRect.intersects(thumbRect),
             qPrintable(QStringLiteral("meter %1, %2 lane %3, %4, thumb to %5")
                            .arg(meterRect.top()).arg(meterRect.left())
                            .arg(laneRect.bottom()).arg(laneRect.left()).arg(thumbRect.bottom())));
    QVERIFY(thumbRect.bottom() <= meterRect.top());

    // The spectrogram: the set's fill; the ticks with the scale.
    QObject *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
    QVERIFY(palette != nullptr);
    const auto fillOf = [&](const char *set) {
        return qvariant_cast<QObject *>(palette->property(set))->property("meterFill").value<QColor>();
    };
    QCOMPARE(meter->property("fillColor").value<QColor>(), fillOf("spectrogramPlot"));
    QCOMPARE(fillOf("spectrogramPlot"), QColor(QStringLiteral("#c149a0")));
    // Every property of the meter but its colours, which decide
    // what it reads and where on its scale: the same in either mode, and
    // with or without the spectrogram's scale.
    const auto reading = [&]() {
        QVariantMap values;
        for (const char *name : {"sourcePath", "laneCount", "active", "playing", "durationSeconds",
                                 "channelCountHint", "clock", "width", "height"}) {
            values.insert(QString::fromLatin1(name), meter->property(name));
        }
        return values;
    };
    const QVariantMap spectrogramReading = reading();
    bridge->setProperty("showSpectrogramScale", true);
    QTest::qWait(50);
    QCOMPARE(reading(), spectrogramReading);
    // The waveform: its own fill, and the same meter.
    QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 1));
    QTRY_COMPARE(meter->property("fillColor").value<QColor>(), fillOf("waveformPlot"));
    QCOMPARE(qobject_cast<LevelMeterItem *>(child(window, "levelMeter")), meter);
    QCOMPARE(reading(), spectrogramReading);
    QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 0));
    QTRY_VERIFY(meter->property("fillColor").value<QColor>() == fillOf("spectrogramPlot"));
    // Its marks are where its scale puts -6, -12 and -24 dB, whatever the
    // mode: the meter's own mapping, the same as the levels'.
    const double scaleHeight = 300;
    const std::vector<int> rows = LevelMeterItem::markRows(scaleHeight);
    QCOMPARE(rows.size(), std::size_t(3));
    const double levels[] = {-24.0, -12.0, -6.0};
    for (std::size_t i = 0; i < rows.size(); ++i) {
        QCOMPARE(rows[i], int(std::floor(LevelMeterItem::meterPosition(levels[i], scaleHeight))));
    }
    QCOMPARE(LevelMeterItem::meterPosition(-6.0, scaleHeight), 0.8 * scaleHeight);
}

void UiMenusTest::checkEditMenuNamesItsUndoAndRedoAndClearsTheQueue(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QObject *editMenu = menuNamed(window, "editMenu");
    QQuickItem *undo = menuItems(editMenu).value(0);
    QQuickItem *redo = menuItems(editMenu).value(1);
    QQuickItem *clear = menuItemWithText(editMenu, QStringLiteral("Clear Queue"));
    QVERIFY(undo != nullptr && redo != nullptr && clear != nullptr);

    QVERIFY(!undo->isEnabled());
    QVERIFY(!redo->isEnabled());
    QVERIFY(!clear->isEnabled());
    bridge->setProperty("queueUndoId", 7.0);
    const QStringList names{QStringLiteral("Undo Clear Queue"), QStringLiteral("Undo Remove from Queue"),
                            QStringLiteral("Undo Replace Queue"), QStringLiteral("Undo Move in Queue"),
                            QStringLiteral("Undo Add to Queue"), QStringLiteral("Undo Play Next")};
    for (qsizetype kind = 1; kind <= names.size(); ++kind) {
        bridge->setProperty("queueUndoKind", static_cast<int>(kind));
        QTRY_COMPARE(withoutMnemonic(undo->property("text").toString()), names.at(kind - 1));
    }
    QVERIFY(undo->isEnabled());
    QMetaObject::invokeMethod(qvariant_cast<QObject *>(undo->property("action")), "trigger");
    QTRY_VERIFY(bridge->property("queueCommands").toStringList().contains(QStringLiteral("undo 7")));

    // Redo is named as Undo is, and only while the backend offers one.
    QCOMPARE(withoutMnemonic(redo->property("text").toString()), QStringLiteral("Redo"));
    QVERIFY(!redo->isEnabled());
    bridge->setProperty("queueRedoId", 8.0);
    const QStringList redoNames{QStringLiteral("Redo Clear Queue"), QStringLiteral("Redo Remove from Queue"),
                                QStringLiteral("Redo Replace Queue"), QStringLiteral("Redo Move in Queue"),
                                QStringLiteral("Redo Add to Queue"), QStringLiteral("Redo Play Next")};
    for (qsizetype kind = 1; kind <= redoNames.size(); ++kind) {
        bridge->setProperty("queueRedoKind", static_cast<int>(kind));
        QTRY_COMPARE(withoutMnemonic(redo->property("text").toString()), redoNames.at(kind - 1));
    }
    QVERIFY(redo->isEnabled());
    QMetaObject::invokeMethod(qvariant_cast<QObject *>(redo->property("action")), "trigger");
    QTRY_VERIFY(bridge->property("queueCommands").toStringList().contains(QStringLiteral("redo 8")));
    bridge->setProperty("queueRedoId", 0.0);
    bridge->setProperty("queueRedoKind", 0);
    QTRY_VERIFY(!redo->isEnabled());

    bridge->setProperty("queueRows", sampleQueueRows(2));
    bridge->setProperty("queueLength", 2);
    QTRY_VERIFY(clear->isEnabled());
    QMetaObject::invokeMethod(qvariant_cast<QObject *>(clear->property("action")), "trigger");
    QTRY_VERIFY(bridge->property("queueCommands").toStringList().contains(QStringLiteral("clear")));
}

void UiMenusTest::checkFindOpensSearchOnCtrlF(QQuickWindow *window) {
    QObject *search = child(window, "globalSearchController");
    QVERIFY(search != nullptr);
    QVERIFY(!search->property("dialogVisible").toBool());

    window->contentItem()->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(search->property("dialogVisible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!search->property("dialogVisible").toBool());

    // And from the Edit menu.
    QQuickItem *find = menuItemWithText(menuNamed(window, "editMenu"), QStringLiteral("Find in Library…"));
    QVERIFY(find != nullptr);
    QMetaObject::invokeMethod(qvariant_cast<QObject *>(find->property("action")), "trigger");
    QTRY_VERIFY(search->property("dialogVisible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!search->property("dialogVisible").toBool());
}

// The lists of key sequences the settings keep for changed shortcuts
// (#458): QKeySequence::listToString's portable text, read into each
// sequence's portable text and written back, whatever form a sequence comes
// in, without empty sequences or repeats.
void UiMenusTest::standardKeysReadAndWriteTheListsTheSettingsKeep() {
    QCOMPARE(StandardKeys::splitSequences(QStringLiteral("Media Play; Space")),
             (QStringList{QStringLiteral("Media Play"), QStringLiteral("Space")}));
    QCOMPARE(StandardKeys::splitSequences(QStringLiteral("Ctrl+K, Ctrl+P; Shift+F11")),
             (QStringList{QStringLiteral("Ctrl+K, Ctrl+P"), QStringLiteral("Shift+F11")}));
    QVERIFY(StandardKeys::splitSequences(QString()).isEmpty());
    QCOMPARE(StandardKeys::splitSequences(QStringLiteral("Ctrl+P; Ctrl+P")), QStringList{QStringLiteral("Ctrl+P")});

    QCOMPARE(StandardKeys::portableText(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Comma)),
             QStringLiteral("Ctrl+Alt+,"));
    QCOMPARE(StandardKeys::portableText(QStringLiteral("ctrl+shift+m")), QStringLiteral("Ctrl+Shift+M"));
    QVERIFY(StandardKeys::portableText(QString()).isEmpty());
    QVERIFY(StandardKeys::portableText(QKeySequence()).isEmpty());

    QCOMPARE(StandardKeys::joinSequences({QStringLiteral("Media Play"), QVariant::fromValue(QKeySequence(Qt::Key_Space)),
                                          QString(), QStringLiteral("Space")}),
             QStringLiteral("Media Play; Space"));
    QVERIFY(StandardKeys::joinSequences({}).isEmpty());
    QVERIFY(StandardKeys::joinSequences({QString()}).isEmpty());
    // Back and forth.
    const QString text = QStringLiteral("Ctrl+Alt+P; Media Play; Ctrl+=");
    QCOMPARE(StandardKeys::joinSequences(QVariant(StandardKeys::splitSequences(text)).toList()), text);
}

// Each binding of an action's standard key triggers it, not only the first
// (#581): Open's Ctrl+O and Open key, Undo's Ctrl+Z, Alt+Backspace and Undo
// key, Redo's, and Find's Ctrl+F and Find key. The first is the action's
// shortcut, which its menu item shows.
void UiMenusTest::checkStandardKeysTriggerTheirActionsByEveryBinding(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueUndoId", 3.0);
    bridge->setProperty("queueUndoKind", 2);
    bridge->setProperty("queueRedoId", 4.0);
    bridge->setProperty("queueRedoKind", 2);
    QObject *search = child(window, "globalSearchController");
    QObject *fileDialog = child(window, "externalFileDialog");
    QVERIFY(search != nullptr && fileDialog != nullptr);

    struct Key {
        const char *action;
        QKeySequence::StandardKey key;
        // Closes what the action opened.
        std::function<void()> close;
    };
    const QList<Key> keys{
        {"openFilesAction", QKeySequence::Open,
         [&] {
             QTRY_VERIFY(fileDialog->property("visible").toBool());
             QMetaObject::invokeMethod(fileDialog, "close");
             QTRY_VERIFY(!fileDialog->property("visible").toBool());
         }},
        {"undoQueueChangeAction", QKeySequence::Undo, [] {}},
        {"redoQueueChangeAction", QKeySequence::Redo, [] {}},
        {"findAction", QKeySequence::Find,
         [&] {
             QTRY_VERIFY(search->property("dialogVisible").toBool());
             QTest::keyClick(window, Qt::Key_Escape);
             QTRY_VERIFY(!search->property("dialogVisible").toBool());
         }},
    };
    for (const Key &key : keys) {
        QObject *action = child(window, key.action);
        QVERIFY2(action != nullptr, key.action);
        const QList<QKeySequence> bindings = QKeySequence::keyBindings(key.key);
        // Each has more than one wherever the tests run.
        QVERIFY2(bindings.size() > 1, key.action);
        for (const QKeySequence &binding : bindings) {
            const QString name = QStringLiteral("%1 %2").arg(QLatin1String(key.action), binding.toString());
            QVERIFY2(action->property("enabled").toBool(), qPrintable(name));
            QSignalSpy triggered(action, SIGNAL(triggered(QObject *)));
            window->requestActivate();
            QTRY_VERIFY(window->isActive());
            window->contentItem()->forceActiveFocus();
            QTest::keySequence(window, binding);
            QTRY_VERIFY2_WITH_TIMEOUT(triggered.count() == 1, qPrintable(name), 1000);
            key.close();
            if (QTest::currentTestFailed()) {
                return;
            }
        }
        QCOMPARE(action->property("primaryKeyBinding").toString(), bindings.first().toString(QKeySequence::PortableText));
    }
    // QTest's, as it gives the Open, Undo and Find keys no text.
    dropCapturedMessagesMatching(QRegularExpression(QStringLiteral("^keyToAscii Unhandled key code Qt::Key_\\w+$")));
}

void UiMenusTest::checkShortcutsAreTakenOnceEach(QQuickWindow *window) {

    QHash<QString, QString> owners;
    for (QObject *action : actionsOf(window)) {
        const QVariant shortcut = action->property("shortcut");
        const QVariant keyBindings = action->property("keyBindings");
        QList<QKeySequence> sequences;
        if (keyBindings.isValid()) {
            // A ShortcutAction's: all its bindings, which the window takes
            // for it. Qt's Action would take its own for every item that
            // shows it as well (#870).
            QVERIFY2(shortcut.toString().isEmpty(), qPrintable(action->objectName()));
            for (const QString &binding : keyBindings.toStringList()) {
                sequences << QKeySequence(binding);
            }
        } else if (shortcut.typeId() == QMetaType::Int) {
            sequences = QKeySequence::keyBindings(static_cast<QKeySequence::StandardKey>(shortcut.toInt()));
        } else if (!shortcut.toString().isEmpty()) {
            sequences << QKeySequence(shortcut.toString());
        }
        for (const QKeySequence &sequence : std::as_const(sequences)) {
            const QString key = sequence.toString();
            const QString name = withoutMnemonic(action->property("text").toString());
            QVERIFY2(!owners.contains(key),
                     qPrintable(QStringLiteral("%1 is both %2's and %3's").arg(key, owners.value(key), name)));
            owners.insert(key, name);
        }
    }
    // Redo's keys are Redo's.
    for (const QKeySequence &redo : QKeySequence::keyBindings(QKeySequence::Redo)) {
        QCOMPARE(owners.value(redo.toString()), QStringLiteral("Redo"));
    }
    // KDE's own: Ctrl+M shows the menu bar.
    QVERIFY(!owners.contains(QStringLiteral("Ctrl+M")));
    // The key hints of the context menus register nothing.
    for (QQuickItem *hint : window->findChildren<QQuickItem *>()) {
        if (hint->property("keyHint").isValid()) {
            QVERIFY(qvariant_cast<QObject *>(hint->property("action")) == nullptr);
        }
    }
}

void UiMenusTest::checkShortcutsTriggerTheirActions(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    bridge->setProperty("queueUndoId", 3.0);
    bridge->setProperty("queueUndoKind", 2);
    bridge->setProperty("queueRedoId", 4.0);
    bridge->setProperty("queueRedoKind", 2);

    struct Press {
        const char *action;
        Qt::Key key;
        Qt::KeyboardModifiers modifiers;
    };
    const QList<Press> presses{
        {"playPauseAction", Qt::Key_Space, Qt::NoModifier},
        {"stopAction", Qt::Key_Space, Qt::ControlModifier | Qt::ShiftModifier},
        {"previousAction", Qt::Key_Left, Qt::ControlModifier},
        {"nextAction", Qt::Key_Right, Qt::ControlModifier},
        {"volumeUpAction", Qt::Key_Up, Qt::AltModifier},
        {"volumeDownAction", Qt::Key_Down, Qt::AltModifier},
        {"muteAction", Qt::Key_M, Qt::ControlModifier | Qt::ShiftModifier},
        {"undoQueueChangeAction", Qt::Key_Z, Qt::ControlModifier},
        {"redoQueueChangeAction", Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier},
        {"waveformModeAction", Qt::Key_2, Qt::ControlModifier},
        {"spectrogramModeAction", Qt::Key_1, Qt::ControlModifier},
        {"selectNextTrackAction", Qt::Key_Down, Qt::ControlModifier},
        {"selectPreviousTrackAction", Qt::Key_Up, Qt::ControlModifier},
        {"moveTrackDownAction", Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier},
        {"moveTrackUpAction", Qt::Key_Up, Qt::ControlModifier | Qt::ShiftModifier},
    };
    window->contentItem()->forceActiveFocus();
    for (const Press &press : presses) {
        QObject *action = child(window, press.action);
        QVERIFY2(action != nullptr, press.action);
        QVERIFY2(action->property("enabled").toBool(), press.action);
        QSignalSpy triggered(action, SIGNAL(triggered(QObject *)));
        // Twice: a key two actions shared would go to each in turn.
        QTest::keyClick(window, press.key, press.modifiers);
        QTest::keyClick(window, press.key, press.modifiers);
        QTRY_COMPARE_WITH_TIMEOUT(triggered.count(), 2, 1000);
    }
}

void UiMenusTest::checkQueueContextMenuShowsKeysItDoesNotTake(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 1) != nullptr);

    rightClick(window, viewRow(window, "playlistView", 1));
    QObject *menu = nullptr;
    QTRY_VERIFY((menu = visibleMenu(window, QStringLiteral("playlistContextMenu"))) != nullptr);
    QTRY_VERIFY(menu->property("opened").toBool());
    QCOMPARE(rowsOf(menu),
             (QStringList{
                 QStringLiteral("hint|Play|Enter|media-playback-start"),
                 QStringLiteral("hint|Play Next|Q|media-playlist-append-next"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Show in Library||view-list-tree"),
                 QStringLiteral("item|Open Containing Folder||folder-open"),
                 QStringLiteral("item|Edit Tags…||document-edit"),
                 QStringLiteral("sep"),
                 QStringLiteral("hint|Move Up|Ctrl+Shift+Up|go-up"),
                 QStringLiteral("hint|Move Down|Ctrl+Shift+Down|go-down"),
                 QStringLiteral("hint|Remove from Queue|Del|list-remove"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Properties||document-properties"),
             }));

    // The key sits where a shortcut does, clear of the item's text.
    QQuickItem *remove = menuItemWithText(menu, QStringLiteral("Remove from Queue"));
    QQuickItem *play = menuItemWithText(menu, QStringLiteral("Play"));
    QVERIFY(remove != nullptr && play != nullptr);
    QQuickItem *hint = itemsNamed(remove, QStringLiteral("menuKeyHint")).value(0);
    QQuickItem *label = textItem(remove->property("contentItem").value<QQuickItem *>(), QStringLiteral("Remove from Queue"));
    QVERIFY(hint != nullptr && label != nullptr);
    QVERIFY(hint->isVisible());
    QVERIFY(sceneRect(label).right() <= sceneRect(hint).left());
    QVERIFY(sceneRect(hint).right() <= sceneRect(remove).right());
    QVERIFY(sceneRect(remove).right() - sceneRect(hint).right() <= 12);
    // Every hint's right edge lines up.
    QQuickItem *playHint = itemsNamed(play, QStringLiteral("menuKeyHint")).value(0);
    QVERIFY(playHint != nullptr);
    QCOMPARE(sceneRect(playHint).right(), sceneRect(hint).right());
    // Not shortcuts: no action, so Enter and Delete stay the views'.
    QVERIFY(qvariant_cast<QObject *>(remove->property("action")) == nullptr);

    // Moving the first row up is not offered.
    QQuickItem *moveUp = menuItemWithText(menu, QStringLiteral("Move Up"));
    QVERIFY(moveUp->isEnabled());
    QMetaObject::invokeMethod(remove, "triggered");
    QTRY_VERIFY(bridge->property("queueCommands").toStringList().contains(QStringLiteral("remove 1")));
    QTRY_VERIFY(!menu->property("visible").toBool());

    rightClick(window, viewRow(window, "playlistView", 0));
    QTRY_VERIFY((menu = visibleMenu(window, QStringLiteral("playlistContextMenu"))) != nullptr);
    QVERIFY(!menuItemWithText(menu, QStringLiteral("Move Up"))->isEnabled());
    QVERIFY(menuItemWithText(menu, QStringLiteral("Move Down"))->isEnabled());
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());
}

// The cover's menus, on the now playing cover and in the album art viewer,
// give Replace from iTunes an icon, as the other menus give their items, so
// its text starts where theirs does.
void UiMenusTest::checkCoverMenusGiveReplaceFromItunesAnIcon(QQuickWindow *window) {
    QStringList found;
    for (const QString &name : {QStringLiteral("albumArtMenu"), QStringLiteral("albumArtViewerContextMenu")}) {
        const QList<QObject *> menus = window->findChildren<QObject *>(name);
        for (QObject *menu : menus) {
            const QStringList rows = rowsOf(menu);
            QVERIFY2(!rows.isEmpty(), qPrintable(name));
            QCOMPARE(rows.first(), QStringLiteral("item|Replace from iTunes\u2026||download"));
        }
        if (!menus.isEmpty()) {
            found << name;
        }
    }
    QVERIFY2(found.contains(QStringLiteral("albumArtMenu")), qPrintable(found.join(QLatin1Char(' '))));
}

void UiMenusTest::checkLibraryContextMenuNamesWhatItActsOn(MainWindowFixture &main) {
    QQuickWindow *window = main.window;
    LibraryTreeModel &libraryModel = main.libraryModel;
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRootCount", 1);
    libraryModel.setExpandedKeys({kArtistKey, kAlbumKey});
    libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree());
    QTRY_VERIFY(viewRow(window, "libraryView", 2) != nullptr);

    const auto openOn = [&](int index) -> QObject * {
        QQuickItem *row = viewRow(window, "libraryView", index);
        if (row == nullptr) {
            return nullptr;
        }
        rightClick(window, row);
        QObject *menu = nullptr;
        if (!QTest::qWaitFor([&]() {
                menu = visibleMenu(window, QStringLiteral("libraryContextMenu"));
                return menu != nullptr && menu->property("opened").toBool();
            })) {
            return nullptr;
        }
        return menu;
    };
    const auto close = [&](QObject *menu) {
        QMetaObject::invokeMethod(menu, "close");
        return QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); });
    };

    QObject *menu = openOn(1);
    QVERIFY(menu != nullptr);
    QCOMPARE(rowsOf(menu),
             (QStringList{
                 QStringLiteral("hint|Play Album|Enter|media-playback-start"),
                 QStringLiteral("hint|Add Album to Queue|Ctrl+Enter|media-playlist-append"),
                 QStringLiteral("hint|Play Next|Shift+Enter|media-playlist-append-next"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Open Folder||folder-open"),
                 QStringLiteral("item|Edit Tags…||document-edit"),
                 QStringLiteral("item|Properties||document-properties"),
                 QStringLiteral("sep"),
                 QStringLiteral("item|Collapse All||collapse-all"),
             }));
    QVERIFY(close(menu));

    menu = openOn(2);
    QVERIFY(menu != nullptr);
    QCOMPARE(rowsOf(menu).mid(0, 3),
             (QStringList{QStringLiteral("hint|Play Track|Enter|media-playback-start"),
                          QStringLiteral("hint|Add Track to Queue|Ctrl+Enter|media-playlist-append"),
                          QStringLiteral("hint|Play Next|Shift+Enter|media-playlist-append-next")}));
    QVERIFY(close(menu));

    // The artist has no tags of its own to edit.
    menu = openOn(0);
    QVERIFY(menu != nullptr);
    const QStringList artistRows = rowsOf(menu);
    QCOMPARE(artistRows.mid(0, 3),
             (QStringList{QStringLiteral("hint|Play Artist|Enter|media-playback-start"),
                          QStringLiteral("hint|Add Artist to Queue|Ctrl+Enter|media-playlist-append"),
                          QStringLiteral("hint|Play Next|Shift+Enter|media-playlist-append-next")}));
    QVERIFY(!artistRows.contains(QStringLiteral("item|Edit Tags…||document-edit")));
    QVERIFY(close(menu));

    // On one of several selected rows, it acts on them all.
    QQuickItem *albumRow = viewRow(window, "libraryView", 1);
    QQuickItem *trackRow = viewRow(window, "libraryView", 2);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(albumRow).center().toPoint());
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, sceneRect(trackRow).center().toPoint());
    QTRY_COMPARE(libraryModel.property("selectionCount").toInt(), 2);
    menu = openOn(2);
    QVERIFY(menu != nullptr);
    QCOMPARE(rowsOf(menu).mid(0, 3),
             (QStringList{QStringLiteral("hint|Play Selection|Enter|media-playback-start"),
                          QStringLiteral("hint|Add Selection to Queue|Ctrl+Enter|media-playlist-append"),
                          QStringLiteral("hint|Play Next|Shift+Enter|media-playlist-append-next")}));
    // Play Next adds them all, marked to play next, as one change.
    QQuickItem *playNext = nullptr;
    for (QQuickItem *item : menuItems(menu)) {
        if (item->objectName() == QLatin1String("libraryPlayNextItem")) {
            playNext = item;
        }
    }
    QVERIFY(playNext != nullptr && playNext->isEnabled());
    QMetaObject::invokeMethod(playNext, "triggered");
    QTRY_COMPARE(bridge->property("playedNextLibraryItems").toInt(), 1);
    QVERIFY(close(menu));
}

void UiMenusTest::checkMenusHaveNoTransitionsOfTheirOwn(QQuickWindow *window) {

    // The style's: Breeze fades a menu in over Kirigami's short duration,
    // which Plasma's animation speed sets.
    QList<QObject *> menus = menusOf(window);
    menus << window->findChildren<QObject *>(QStringLiteral("playlistContextMenu"));
    menus << window->findChildren<QObject *>(QStringLiteral("libraryContextMenu"));
    for (QObject *menu : std::as_const(menus)) {
        auto *enter = qvariant_cast<QObject *>(menu->property("enter"));
        QVERIFY2(enter != nullptr, qPrintable(menu->objectName()));
        // Main.qml and the panes declare none: the style's are in its own file.
        const QString file = qmlContext(enter) != nullptr ? qmlContext(enter)->baseUrl().toString() : QString();
        QVERIFY2(file.contains(QStringLiteral("org/kde/desktop")), qPrintable(menu->objectName() + QLatin1Char(' ') + file));
    }
}

void UiMenusTest::checkSettingsAndHelpOpenTheirPages(QQuickWindow *window) {

    QObject *preferences = child(window, "preferencesDialog");
    QVERIFY(preferences != nullptr);
    QMetaObject::invokeMethod(child(window, "configureAction"), "trigger");
    QTRY_VERIFY(preferences->property("opened").toBool());
    QMetaObject::invokeMethod(preferences, "close");
    QTRY_VERIFY(!preferences->property("visible").toBool());

    // Configure Keyboard Shortcuts, by its Ctrl+Alt+, too (#458); not while
    // a viewer is open, as Configure.
    QObject *shortcuts = child(window, "keyboardShortcutsDialog");
    QObject *shortcutsAction = child(window, "configureShortcutsAction");
    QVERIFY(shortcuts != nullptr && shortcutsAction != nullptr);
    QVERIFY(shortcutsAction->property("enabled").toBool());
    window->requestActivate();
    QTRY_VERIFY(window->isActive());
    QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(shortcuts->property("opened").toBool());
    QMetaObject::invokeMethod(shortcuts, "close");
    QTRY_VERIFY(!shortcuts->property("visible").toBool());
    QTRY_VERIFY(window->isActive());
    QObject *viewer = child(window, "viewerController");
    QVERIFY(viewer != nullptr);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(window->property("viewerOpen").toBool());
    QVERIFY(!shortcutsAction->property("enabled").toBool());
    QVERIFY(!child(window, "configureAction")->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!window->property("viewerOpen").toBool());

    // About KDE: KDE's icon and its words, with links.
    QObject *aboutKde = child(window, "aboutKdeDialog");
    QVERIFY(aboutKde != nullptr);
    QMetaObject::invokeMethod(child(window, "aboutKdeAction"), "trigger");
    QTRY_VERIFY(aboutKde->property("opened").toBool());
    QCOMPARE(aboutKde->property("title").toString(), QStringLiteral("About KDE"));
    auto *icon = aboutKde->findChild<QQuickItem *>(QStringLiteral("aboutKdeIcon"));
    auto *text = aboutKde->findChild<QQuickItem *>(QStringLiteral("aboutKdeText"));
    QVERIFY(icon != nullptr && text != nullptr);
    QCOMPARE(icon->property("source").toString(), QStringLiteral("kde"));
    QVERIFY(icon->property("valid").toBool());
    QVERIFY(text->property("text").toString().startsWith(QStringLiteral("<b>KDE</b> is a world-wide community")));
    QTest::keyClick(aboutKde->property("contentItem").value<QQuickItem *>()->window(), Qt::Key_Escape);
    QTRY_VERIFY(!aboutKde->property("visible").toBool());

    // Report Bug… opens the project's issue form in the browser; the test
    // only reads where it goes.
    QCOMPARE(window->property("bugReportUrl").toString(),
             QStringLiteral("https://github.com/Tiaxi/ferrous/issues/new"));
}

void UiMenusTest::checkAboutKdeLinksTakeTheKeyboard(QQuickWindow *window) {
    UrlRecorder opened;
    QDesktopServices::setUrlHandler(QStringLiteral("https"), &opened, "open");
    const auto unsetHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });

    QObject *dialog = child(window, "aboutKdeDialog");
    QVERIFY(dialog != nullptr);
    QMetaObject::invokeMethod(child(window, "aboutKdeAction"), "trigger");
    QTRY_VERIFY(dialog->property("opened").toBool());
    const QStringList urls{QStringLiteral("https://www.gnu.org/philosophy/free-sw.html"),
                           QStringLiteral("https://community.kde.org/Get_Involved"),
                           QStringLiteral("https://kde.org/donate/"), QStringLiteral("https://kde.org/")};
    QList<QQuickItem *> links;
    QObject *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
    QVERIFY(palette != nullptr);
    for (int i = 0; i < 4; ++i) {
        auto *link = dialog->findChild<QQuickItem *>(QStringLiteral("aboutKdeLink%1").arg(i));
        QVERIFY(link != nullptr);
        QCOMPARE(link->property("url").toString(), urls.at(i));
        // The window's link colour, which reads on the dialog (the theme's
        // own link was 4.3:1 on Breeze Light's view).
        QCOMPARE(link->property("color").value<QColor>().name(QColor::HexArgb),
                 palette->property("link").value<QColor>().name(QColor::HexArgb));
        // A link to assistive technology, named as it reads.
        QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(link);
        QVERIFY(iface != nullptr);
        QCOMPARE(iface->role(), QAccessible::Link);
        QVERIFY(!link->property("text").toString().isEmpty());
        QCOMPARE(iface->text(QAccessible::Name), link->property("text").toString());
        links.push_back(link);
    }
    // In reading order: each link after the one before it.
    for (int i = 1; i < 4; ++i) {
        const QRectF before = sceneRect(links.at(i - 1));
        const QRectF after = sceneRect(links.at(i));
        QVERIFY(after.top() > before.top() || (after.top() == before.top() && after.left() > before.left()));
    }

    // Tab reaches every link, in that order, with the focus ring on it.
    QQuickWindow *dialogWindow = links.first()->window();
    QStringList reached;
    for (int press = 0; press < 12 && reached.size() < 4; ++press) {
        QTest::keyClick(dialogWindow, Qt::Key_Tab);
        QQuickItem *focus = dialogWindow->activeFocusItem();
        if (!links.contains(focus)) {
            continue;
        }
        reached << focus->objectName();
        for (QQuickItem *link : std::as_const(links)) {
            QQuickItem *ring = itemsNamed(link, QStringLiteral("dialogLinkFocusRing")).value(0);
            QVERIFY(ring != nullptr);
            QCOMPARE(ring->isVisible(), link == focus);
        }
    }
    QCOMPARE(reached, (QStringList{QStringLiteral("aboutKdeLink0"), QStringLiteral("aboutKdeLink1"),
                                   QStringLiteral("aboutKdeLink2"), QStringLiteral("aboutKdeLink3")}));

    // Enter and Space open the focused link.
    links.at(2)->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(links.at(2)->hasActiveFocus());
    QTest::keyClick(dialogWindow, Qt::Key_Return);
    QTRY_COMPARE(opened.urls, (QList<QUrl>{QUrl(urls.at(2))}));
    links.at(0)->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(links.at(0)->hasActiveFocus());
    QTest::keyClick(dialogWindow, Qt::Key_Space);
    QTRY_COMPARE(opened.urls, (QList<QUrl>{QUrl(urls.at(2)), QUrl(urls.at(0))}));
    QVERIFY(dialog->property("visible").toBool());
    QMetaObject::invokeMethod(dialog, "close");
    QTRY_VERIFY(!dialog->property("visible").toBool());
}

// A library folder's, an artist's and an album's Open Folder opens that
// folder; a track's Open Containing Folder the one it is in (all four said
// Open Containing Folder, and three opened the row's own).
void UiMenusTest::openFolderNamesWhereItGoes() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    bridgeOf(window)->setProperty("libraryRootCount", 2);
    main.libraryModel.setExpandedKeys({kRootKey, kArtistKey, kAlbumKey});
    main.libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree(true));
    QTRY_VERIFY(viewRow(window, "libraryView", 3) != nullptr);
    const QStringList names{QStringLiteral("Open Folder"), QStringLiteral("Open Folder"),
                            QStringLiteral("Open Folder"), QStringLiteral("Open Containing Folder")};
    for (int row = 0; row < names.size(); ++row) {
        rightClick(window, viewRow(window, "libraryView", row));
        QObject *menu = nullptr;
        QTRY_VERIFY((menu = visibleMenu(window, QStringLiteral("libraryContextMenu"))) != nullptr
                    && menu->property("opened").toBool());
        QString shown;
        for (QQuickItem *item : menuItems(menu)) {
            if (item != nullptr && item->objectName() == QStringLiteral("libraryOpenFolderItem")) {
                shown = withoutMnemonic(item->property("text").toString());
                QCOMPARE(iconOf(item), QStringLiteral("folder-open"));
                QVERIFY(item->isEnabled());
            }
        }
        QCOMPARE(shown, names.at(row));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QTRY_VERIFY(!menu->property("visible").toBool());
        window->requestActivate();
        QTRY_VERIFY(window->isActive());
    }
}

// Properties ends the row's own commands in the queue's menu and in the
// library's on every kind of row: last in the queue's, as in Dolphin, and
// in the library's last before Collapse All, which acts on the whole tree
// and ends the menu after a separator (alone between two separators, it
// split the row's commands from Properties). It asks for what the row
// stands for: a track's file, or a library row's tracks by its key; on one
// of several selected rows, for them all. File's Library Properties asks
// for the whole library.
void UiMenusTest::propertiesEndsEveryRowsCommandsAndAsksForItsItems() {
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQmlComponent recorderComponent(&engine);
    recorderComponent.setData(QByteArrayLiteral("import QtQml\n"
                                                "QtObject {\n"
                                                "    property var requests: []\n"
                                                "    function load(request) { requests = requests.concat([request]); return false }\n"
                                                "    function close() {}\n"
                                                "}\n"),
                              QUrl());
    QObject *recorder = recorderComponent.create();
    QVERIFY2(recorder != nullptr, qPrintable(recorderComponent.errorString()));
    recorder->setParent(&engine);
    engine.rootContext()->setContextProperty(QStringLiteral("itemProperties"), recorder);
    QQuickWindow *window = loadMainWindow(engine, libraryModel, wideWindow());
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    const auto lastRequest = [recorder]() {
        const QVariantList requests = recorder->property("requests").toList();
        return requests.isEmpty() ? QVariantMap{} : requests.last().toMap();
    };
    const auto rowItem = [](const QString &key) {
        return QVariantMap{{QStringLiteral("kind"), QStringLiteral("row")}, {QStringLiteral("key"), key}};
    };
    const QVariantMap trackItem{{QStringLiteral("kind"), QStringLiteral("track")}, {QStringLiteral("path"), kTrackPath}};
    // Opens the menu of `viewName`'s row `index`, checks that Properties
    // ends it, or in the library's ends the row's commands before
    // Collapse All, and triggers it.
    const auto triggerProperties = [&](const char *viewName, const char *menuName, const char *itemName, int index) {
        QQuickItem *row = viewRow(window, viewName, index);
        if (row == nullptr) {
            return false;
        }
        rightClick(window, row);
        QObject *menu = nullptr;
        if (!QTest::qWaitFor([&]() {
                menu = visibleMenu(window, QString::fromLatin1(menuName));
                return menu != nullptr && menu->property("opened").toBool();
            })) {
            return false;
        }
        const bool library = QLatin1String(menuName) == QLatin1String("libraryContextMenu");
        QStringList rows = rowsOf(menu);
        QList<QQuickItem *> items = menuItems(menu);
        bool ends = true;
        if (library) {
            // Collapse All, after a separator, ends the menu.
            ends = rows.size() >= 3 && rows.takeLast() == QStringLiteral("item|Collapse All||collapse-all")
                && rows.takeLast() == QStringLiteral("sep") && items.size() >= 2
                && items.takeLast()->objectName() == QLatin1String("libraryCollapseAllItem");
            if (ends) {
                items.removeLast();
            }
        }
        QQuickItem *last = items.isEmpty() ? nullptr : items.last();
        // Properties follows the row's commands with no separator in the
        // library's menu, and after one in the queue's.
        ends = ends && rows.size() >= 2 && rows.last() == QStringLiteral("item|Properties||document-properties")
            && (rows.at(rows.size() - 2) == QStringLiteral("sep")) != library && last != nullptr
            && last->objectName() == QLatin1String(itemName) && last->isEnabled();
        if (!ends) {
            qWarning() << "the menu of row" << index << "is" << rowsOf(menu);
            QMetaObject::invokeMethod(menu, "close");
            return false;
        }
        QMetaObject::invokeMethod(last, "triggered");
        QMetaObject::invokeMethod(menu, "close");
        if (!QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); })) {
            return false;
        }
        window->requestActivate();
        return QTest::qWaitFor([&]() { return window->isActive(); });
    };

    bridge->setProperty("libraryRootCount", 2);
    libraryModel.setExpandedKeys({kRootKey, kArtistKey, kAlbumKey, kSectionKey});
    libraryModel.setLibraryTreeFromBinary(artistAlbumTrackTree(true, true));
    QTRY_VERIFY(viewRow(window, "libraryView", 4) != nullptr);
    const struct {
        QString subject;
        QVariantMap item;
    } libraryRows[] = {
        {QStringLiteral("root"), rowItem(kRootKey)},       {QStringLiteral("artist"), rowItem(kArtistKey)},
        {QStringLiteral("album"), rowItem(kAlbumKey)},     {QStringLiteral("section"), rowItem(kSectionKey)},
        {QStringLiteral("track"), trackItem},
    };
    for (int index = 0; index < 5; ++index) {
        QVERIFY2(triggerProperties("libraryView", "libraryContextMenu", "libraryPropertiesItem", index),
                 qPrintable(libraryRows[index].subject));
        const QVariantMap request = lastRequest();
        QCOMPARE(request.value(QStringLiteral("subject")).toString(), libraryRows[index].subject);
        QCOMPARE(request.value(QStringLiteral("items")).toList(), QVariantList{libraryRows[index].item});
    }
    QCOMPARE(lastRequest().value(QStringLiteral("title")).toString(), QStringLiteral("Second"));

    // On one of several selected rows: all of them.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      sceneRect(viewRow(window, "libraryView", 2)).center().toPoint());
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                      sceneRect(viewRow(window, "libraryView", 4)).center().toPoint());
    QTRY_COMPARE(libraryModel.property("selectionCount").toInt(), 2);
    QVERIFY(triggerProperties("libraryView", "libraryContextMenu", "libraryPropertiesItem", 4));
    QCOMPARE(lastRequest().value(QStringLiteral("subject")).toString(), QStringLiteral("selection"));
    QCOMPARE(lastRequest().value(QStringLiteral("items")).toList(), (QVariantList{rowItem(kAlbumKey), trackItem}));

    // The queue's rows are tracks.
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    QTRY_VERIFY(viewRow(window, "playlistView", 1) != nullptr);
    QVERIFY(triggerProperties("playlistView", "playlistContextMenu", "queuePropertiesItem", 1));
    QCOMPARE(lastRequest().value(QStringLiteral("subject")).toString(), QStringLiteral("track"));
    QCOMPARE(lastRequest().value(QStringLiteral("items")).toList(),
             (QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("track")},
                                       {QStringLiteral("path"), QStringLiteral("/music/1.flac")}}}));

    // File › Library Properties, while the library has a folder.
    QObject *libraryProperties = child(window, "libraryPropertiesMenuItem");
    QVERIFY(libraryProperties != nullptr);
    QVERIFY(libraryProperties->property("enabled").toBool());
    QMetaObject::invokeMethod(libraryProperties, "triggered");
    QCOMPARE(lastRequest().value(QStringLiteral("subject")).toString(), QStringLiteral("library"));
    QCOMPARE(lastRequest().value(QStringLiteral("items")).toList(),
             (QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("library")}}}));
    bridge->setProperty("libraryRootCount", 0);
    QTRY_VERIFY(!libraryProperties->property("enabled").toBool());
}

// Playback's Play/Pause is off with nothing to play, Stop while stopped,
// Previous and Next while the queue is empty, also as that changes with the
// menu open (all of them read as able to act). The transport's buttons are
// off with the items (on first run they stayed lit beside the menu's
// disabled items). The actions stay on, and with them the shortcuts, which
// act as before.
void UiMenusTest::playbackItemsAreOffWhereTheyCannotAct() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *menu = menuNamed(window, "playbackMenu");
    QVERIFY(menu != nullptr);
    struct Command {
        const char *action;
        Qt::Key key;
        Qt::KeyboardModifiers modifiers;
        QString text;
        const char *button;
    };
    const QList<Command> commands{
        {"playPauseAction", Qt::Key_Space, Qt::NoModifier, QString(), "transportButton_playPause"},
        {"stopAction", Qt::Key_Space, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("Stop"),
         "transportButton_stop"},
        {"previousAction", Qt::Key_Left, Qt::ControlModifier, QStringLiteral("Previous"), "transportButton_previous"},
        {"nextAction", Qt::Key_Right, Qt::ControlModifier, QStringLiteral("Next"), "transportButton_next"},
    };
    const struct {
        QString state;
        int queue;
        bool playPause;
        bool stop;
        bool skip;
    } states[] = {
        {QStringLiteral("Stopped"), 0, false, false, false}, {QStringLiteral("Stopped"), 3, true, false, true},
        {QStringLiteral("Playing"), 3, true, true, true},    {QStringLiteral("Paused"), 3, true, true, true},
        {QStringLiteral("Playing"), 0, true, true, false},   {QStringLiteral("Stopped"), 0, false, false, false},
    };
    // Play/Pause's item names what it does now.
    const auto textOf = [](const Command &command, const QString &state) {
        if (!command.text.isEmpty()) {
            return command.text;
        }
        return state == QStringLiteral("Playing") ? QStringLiteral("Pause") : QStringLiteral("Play");
    };
    for (const bool open : {false, true}) {
        if (open) {
            QMetaObject::invokeMethod(menu, "open");
            QTRY_VERIFY(menu->property("opened").toBool());
        }
        for (const auto &state : states) {
            bridge->setProperty("queueLength", state.queue);
            bridge->setProperty("playbackState", state.state);
            const QByteArray at = QStringLiteral("%1, %2 queued, menu %3")
                                      .arg(state.state).arg(state.queue).arg(open).toUtf8();
            for (const Command &command : commands) {
                QQuickItem *item = menuItemWithText(menu, textOf(command, state.state));
                QVERIFY2(item != nullptr, command.action);
                const bool can = command.button == QByteArrayLiteral("transportButton_playPause") ? state.playPause
                    : command.text == QStringLiteral("Stop")                                    ? state.stop
                                                                                                : state.skip;
                // The item's own switch: a closed menu's items are in no
                // window to be enabled in.
                QVERIFY2(item->property("enabled").toBool() == can, (command.action + QByteArray(": ") + at).constData());
                QObject *action = child(window, command.action);
                QVERIFY2(action->property("enabled").toBool(), at.constData());
                // The transport's button of the same action, off with it.
                QQuickItem *button = named(window, command.button);
                QVERIFY2(button != nullptr, command.button);
                QVERIFY2(button->isEnabled() == can, (command.button + QByteArray(": ") + at).constData());
            }
        }
    }

    // With nothing to act on (the last state), a click on an item that is
    // off does nothing.
    QQuickItem *next = menuItemWithText(menu, QStringLiteral("Next"));
    QVERIFY(next->window() != nullptr);
    QSignalSpy picked(child(window, "nextAction"), SIGNAL(triggered(QObject *)));
    QTest::mouseClick(next->window(), Qt::LeftButton, Qt::NoModifier, sceneRect(next).center().toPoint());
    QCoreApplication::processEvents();
    QCOMPARE(picked.count(), 0);
    QMetaObject::invokeMethod(menu, "close");
    QTRY_VERIFY(!menu->property("visible").toBool());
    window->requestActivate();
    QTRY_VERIFY(window->isActive());
    window->contentItem()->forceActiveFocus();

    // The keys trigger their actions whether the items and the buttons are
    // off or on: what they then do is the backend's, as it is MPRIS's, which
    // calls the bridge and no action. A button acts only while it is on.
    for (const int queued : {0, 3}) {
        bridge->setProperty("queueLength", queued);
        bridge->setProperty("playbackState", queued > 0 ? QStringLiteral("Playing") : QStringLiteral("Stopped"));
        for (const Command &command : commands) {
            QObject *action = child(window, command.action);
            QSignalSpy triggered(action, SIGNAL(triggered(QObject *)));
            QTest::keyClick(window, command.key, command.modifiers);
            QTRY_COMPARE(triggered.count(), 1);
            QQuickItem *button = named(window, command.button);
            QVERIFY(button != nullptr);
            // Play/Pause's button acts by Play or Pause, as it shows them.
            auto *buttonAction = qvariant_cast<QObject *>(button->property("action"));
            QVERIFY(buttonAction != nullptr);
            QSignalSpy clicked(buttonAction, SIGNAL(triggered(QObject *)));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(button).center().toPoint());
            QCoreApplication::processEvents();
            QTRY_COMPARE(clicked.count(), queued > 0 ? 1 : 0);
        }
    }
}

// The button copies its action's enabled whenever that changes: an item
// that cannot act stays off as its action comes back, and one that can is
// off with its action.
void UiMenusTest::playbackItemsKeepTheirStateAsTheActionsChange() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *menu = menuNamed(window, "playbackMenu");
    QQuickItem *next = menuItemWithText(menu, QStringLiteral("Next"));
    QObject *action = child(window, "nextAction");
    QVERIFY(next != nullptr && action != nullptr);
    for (const int queued : {0, 3, 0}) {
        bridge->setProperty("queueLength", queued);
        for (const bool actionOn : {false, true}) {
            QVERIFY(action->setProperty("enabled", actionOn));
            QCOMPARE(next->property("enabled").toBool(), actionOn && queued > 0);
        }
    }
}

// A heading inside a menu starts a group, with a separator over it unless
// it is first (Shuffle ran into Repeat's).
void UiMenusTest::everyMenuHeadingStartsItsGroup() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    int headings = 0;
    for (QObject *menu : menusOf(window)) {
        const QStringList rows = rowsOf(menu);
        for (qsizetype i = 0; i < rows.size(); ++i) {
            if (!rows.at(i).startsWith(QStringLiteral("heading|"))) {
                continue;
            }
            QVERIFY2(i == 0 || rows.at(i - 1) == QStringLiteral("sep"), qPrintable(rows.at(i)));
            ++headings;
        }
    }
    QCOMPARE(headings, 2);
}


// The menus go to Plasma's Global Menu while one takes them, as KDE's apps'
// do, and the window's bar is hidden then; without one (offscreen, as
// here), the window keeps its bar. The native menus are the window's, from
// the same actions: words, shortcuts, marks and whether they can act, as
// these change, and a pick of a native item does what the window's does.
// The keys stay the window's actions', each taken once.
void UiMenusTest::globalMenuTakesTheMenusOnlyWhileThereIsOne() {
    MainWindowFixture main(wideWindow());
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    auto *menuBar = qobject_cast<QQuickItem *>(menuBarOf(window));
    auto *content = qvariant_cast<QQuickItem *>(window->property("contentItem"));
    QVERIFY(menuBar != nullptr && content != nullptr);

    // No Global Menu: the window's bar, as before.
    QVERIFY(!window->property("globalMenuAvailable").toBool());
    QVERIFY(globalMenuBarOf(window) == nullptr);
    QVERIFY(menuBar->isVisible());
    QVERIFY(menuBar->height() > 0);
    const qreal barHeight = menuBar->height();
    const qreal contentTop = content->y();
    const int minimumHeight = window->minimumHeight();

    // A Global Menu takes the menus: the window's bar goes, with its row.
    window->setProperty("globalMenuAvailable", true);
    QVERIFY(globalMenuBarOf(window) != nullptr);
    QVERIFY(!menuBar->isVisible());
    QTRY_COMPARE(content->y(), contentTop - barHeight);
    // The window's minimum no longer counts the bar's row; the transport
    // keeps the room above it that its boxes borrowed from the bar.
    QVERIFY(window->minimumHeight() <= minimumHeight);
    // The native bar is in no window: its items' keys never match there.
    QVERIFY(globalMenuBarOf(window)->parent() == nullptr);
    QCOMPARE(qvariant_cast<QWindow *>(globalMenuBarOf(window)->property("window")), window);
    // The keys trigger the window's actions, and never a native item.
    std::vector<std::unique_ptr<QSignalSpy>> nativeTriggers;
    for (QObject *nativeMenu : listOf(globalMenuBarOf(window), "menus")) {
        for (QObject *native : listOf(nativeMenu, "items")) {
            nativeTriggers.push_back(std::make_unique<QSignalSpy>(native, SIGNAL(triggered())));
        }
    }
    checkShortcutsTriggerTheirActions(window);
    if (QTest::currentTestFailed()) {
        return;
    }
    for (const auto &spy : nativeTriggers) {
        QCOMPARE(spy->count(), 0);
    }
    checkGlobalMenuHasTheWindowsMenus(window);
    if (QTest::currentTestFailed()) {
        return;
    }

    // It is gone again: the window's bar is back, with its row.
    QPointer<QObject> nativeBar = globalMenuBarOf(window);
    window->setProperty("globalMenuAvailable", false);
    QVERIFY(globalMenuBarOf(window) == nullptr);
    QVERIFY(menuBar->isVisible());
    QTRY_COMPARE(content->y(), contentTop);
    QCOMPARE(window->minimumHeight(), minimumHeight);
    QTRY_VERIFY(nativeBar.isNull());
}

void UiMenusTest::checkGlobalMenuHasTheWindowsMenus(QQuickWindow *window) {
    QObject *nativeBar = globalMenuBarOf(window);
    QVERIFY(nativeBar != nullptr);
    // Item for item, as the window's menus show now.
    const auto compareMenus = [&] {
        const QList<QObject *> menus = menusOf(window);
        const QList<QObject *> nativeMenus = listOf(nativeBar, "menus");
        QCOMPARE(nativeMenus.size(), menus.size());
        for (qsizetype m = 0; m < menus.size(); ++m) {
            QObject *menu = menus.at(m);
            QObject *nativeMenu = nativeMenus.at(m);
            const QString title = menu->property("title").toString();
            QCOMPARE(nativeMenu->property("title").toString(), title);
            const QList<QQuickItem *> items = menuItems(menu);
            const QList<QObject *> nativeItems = listOf(nativeMenu, "items");
            QCOMPARE(nativeItems.size(), items.size());
            QObject *radioGroup = nullptr;
            for (qsizetype i = 0; i < items.size(); ++i) {
                QQuickItem *item = items.at(i);
                QObject *native = nativeItems.at(i);
                QVERIFY(item != nullptr && native != nullptr);
                const bool isItem = item->inherits("QQuickMenuItem");
                const QByteArray where = (withoutMnemonic(title) + QStringLiteral(": ")
                                          + (isItem ? withoutMnemonic(item->property("text").toString())
                                                    : QStringLiteral("separator %1").arg(i)))
                                             .toUtf8();
                QVERIFY2(native->property("separator").toBool() == !isItem, where.constData());
                if (!isItem) {
                    continue;
                }
                const bool heading = item->property("isHeading").toBool();
                QVERIFY2(native->property("text").toString() == item->property("text").toString(),
                         where.constData());
                QVERIFY2(native->property("enabled").toBool() == (item->property("enabled").toBool() && !heading),
                         where.constData());
                QVERIFY2(native->property("checkable").toBool() == item->property("checkable").toBool(),
                         where.constData());
                QVERIFY2(native->property("checked").toBool() == item->property("checked").toBool(),
                         where.constData());
                QVERIFY2(QQmlProperty::read(native, QStringLiteral("icon.name")).toString()
                             == (heading ? QString() : QQmlProperty::read(item, QStringLiteral("icon.name")).toString()),
                         where.constData());
                // A glyph of a file of its own too, as About Ferrous's.
                QVERIFY2(QQmlProperty::read(native, QStringLiteral("icon.source")).toUrl()
                             == (heading ? QUrl() : QQmlProperty::read(item, QStringLiteral("icon.source")).toUrl()),
                         where.constData());
                auto *action = qvariant_cast<QObject *>(item->property("action"));
                const QString shortcut = action != nullptr ? shortcutText(shownShortcut(action)) : QString();
                QVERIFY2(shortcutText(native->property("shortcut")) == shortcut, where.constData());
                // The window's radios are radios: one exclusive group a menu.
                auto *indicator = qvariant_cast<QQuickItem *>(item->property("indicator"));
                const bool radio = item->property("checkable").toBool() && indicator != nullptr
                    && indicator->property("elementType").toString() == QStringLiteral("radiobutton");
                auto *group = qvariant_cast<QObject *>(native->property("group"));
                QVERIFY2((group != nullptr) == radio, where.constData());
                if (radio) {
                    QVERIFY2(group->property("exclusive").toBool(), where.constData());
                    if (radioGroup != nullptr && !heading && items.at(i - 1)->property("isHeading").toBool()) {
                        // A heading starts the next group.
                        QVERIFY2(group != radioGroup, where.constData());
                    }
                    radioGroup = group;
                }
            }
        }
    };
    const auto nativeItem = [&](const char *menuName, const QString &text) -> QObject * {
        QObject *menu = menuNamed(window, menuName);
        const qsizetype index = menu != nullptr ? indexOfItem(menu, menuItemWithText(menu, text)) : -1;
        const QList<QObject *> nativeMenus = listOf(nativeBar, "menus");
        const qsizetype menuIndex = menusOf(window).indexOf(menu);
        if (index < 0 || menuIndex < 0) {
            return nullptr;
        }
        return listOf(nativeMenus.at(menuIndex), "items").value(index);
    };
    compareMenus();
    if (QTest::currentTestFailed()) {
        return;
    }
    QObject *bridge = bridgeOf(window);
    QObject *editMenu = menuNamed(window, "editMenu");
    QObject *nativeUndo = listOf(listOf(nativeBar, "menus").value(menusOf(window).indexOf(editMenu)), "items").value(0);
    QVERIFY(nativeUndo != nullptr);
    bridge->setProperty("queueUndoId", 0.0);
    bridge->setProperty("queueUndoKind", 0);
    QTRY_VERIFY(!nativeUndo->property("enabled").toBool());

    // As they change: Undo's words and whether it can act, Repeat's radio,
    // Shuffle's mark, a shortcut the user changed, Play's and Pause's words.
    bridge->setProperty("queueUndoId", 7.0);
    bridge->setProperty("queueUndoKind", 1);
    QTRY_COMPARE(withoutMnemonic(nativeUndo->property("text").toString()), QStringLiteral("Undo Clear Queue"));
    QVERIFY(nativeUndo->property("enabled").toBool());
    bridge->setProperty("repeatMode", 2);
    bridge->setProperty("shuffleEnabled", true);
    bridge->setProperty("keyboardShortcuts", QVariantMap{{QStringLiteral("waveform_mode"), QStringLiteral("Ctrl+3")}});
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QObject *waveform = nativeItem("viewMenu", QStringLiteral("Waveform"));
    QVERIFY(waveform != nullptr);
    QTRY_COMPARE(shortcutText(waveform->property("shortcut")), QStringLiteral("Ctrl+3"));
    QObject *pause = nativeItem("playbackMenu", QStringLiteral("Pause"));
    QVERIFY(pause != nullptr);
    QCOMPARE(withoutMnemonic(pause->property("text").toString()), QStringLiteral("Pause"));
    QVERIFY(pause->property("enabled").toBool());
    compareMenus();
    if (QTest::currentTestFailed()) {
        return;
    }

    // A pick does what the window's item does, and the native marks follow
    // what it did.
    QObject *repeatOne = nativeItem("playbackMenu", QStringLiteral("One Track"));
    QObject *repeatAll = nativeItem("playbackMenu", QStringLiteral("Whole Queue"));
    QObject *shuffle = nativeItem("playbackMenu", QStringLiteral("Shuffle"));
    QVERIFY(repeatOne != nullptr && repeatAll != nullptr && shuffle != nullptr);
    QVERIFY(repeatAll->property("checked").toBool());
    pickNativeItem(repeatOne);
    QTRY_COMPARE(bridge->property("repeatMode").toInt(), 1);
    QTRY_VERIFY(repeatOne->property("checked").toBool());
    QVERIFY(!repeatAll->property("checked").toBool());
    // A radio picked again stays on, as the window's does.
    pickNativeItem(repeatOne);
    QCoreApplication::processEvents();
    QCOMPARE(bridge->property("repeatMode").toInt(), 1);
    QVERIFY(repeatOne->property("checked").toBool());
    QVERIFY(shuffle->property("checked").toBool());
    pickNativeItem(shuffle);
    QTRY_VERIFY(!bridge->property("shuffleEnabled").toBool());
    QVERIFY(!shuffle->property("checked").toBool());
    // Lock Panes, which the window's layout keeps rather than the backend's
    // settings: a pick locks them, and the mark follows the window's item.
    QObject *lock = nativeItem("viewMenu", QStringLiteral("Lock Panes"));
    QObject *lockAction = child(window, "lockPanesAction");
    QObject *layout = child(window, "windowLayoutController");
    QVERIFY(lock != nullptr && lockAction != nullptr && layout != nullptr);
    QVERIFY(lock->property("checkable").toBool());
    QVERIFY(!lock->property("checked").toBool());
    pickNativeItem(lock);
    QTRY_VERIFY(layout->property("panesLocked").toBool());
    QVERIFY(lockAction->property("checked").toBool());
    QTRY_VERIFY(lock->property("checked").toBool());
    QVERIFY(QMetaObject::invokeMethod(lockAction, "trigger"));
    QTRY_VERIFY(!lock->property("checked").toBool());
    QVERIFY(!layout->property("panesLocked").toBool());
    // An item that cannot act does nothing.
    bridge->setProperty("queueRows", QVariantList{});
    bridge->setProperty("queueLength", 0);
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QObject *next = nativeItem("playbackMenu", QStringLiteral("Next"));
    QVERIFY(next != nullptr);
    QTRY_VERIFY(!next->property("enabled").toBool());
    QSignalSpy nextTriggered(child(window, "nextAction"), SIGNAL(triggered(QObject *)));
    pickNativeItem(next);
    QCoreApplication::processEvents();
    QCOMPARE(nextTriggered.count(), 0);
    // An item of no action, Library Properties, does what the window's does.
    QObject *properties = nativeItem("fileMenu", QStringLiteral("Library Properties"));
    QVERIFY(properties != nullptr);
    QVERIFY(!properties->property("enabled").toBool());
    bridge->setProperty("libraryRootCount", 1);
    QTRY_VERIFY(properties->property("enabled").toBool());
    QSignalSpy propertiesTriggered(child(window, "libraryPropertiesMenuItem"), SIGNAL(triggered()));
    pickNativeItem(properties);
    QCOMPARE(propertiesTriggered.count(), 1);
    bridge->setProperty("keyboardShortcuts", QVariantMap{});
    QObject *about = nativeItem("helpMenu", QStringLiteral("About Ferrous"));
    QVERIFY(about != nullptr);
    QVERIFY(!QQmlProperty::read(about, QStringLiteral("icon.source")).toUrl().isEmpty());
    compareMenus();
}

int main(int argc, char **argv) {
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
    // A session bus that is not there: the Global Menu's test makes a
    // native menu bar, which must never reach the desktop's bus, nor find
    // its AppMenu registrar.
    qputenv("DBUS_SESSION_BUS_ADDRESS",
            "unix:path=" + QFile::encodeName(fixtures.filePath(QStringLiteral("no-session-bus"))));
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    UiMenusTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_ui_menus.moc"
